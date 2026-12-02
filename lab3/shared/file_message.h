#pragma once

#include "protocol.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace rdt {

inline constexpr char kFileMagic[] = "RDT1FILE";

inline std::string frame_file(const std::wstring& path, const std::string& body)
{
    std::wstring name = std::filesystem::path(path).filename().wstring();
    std::string utf8 = wide_to_utf8(name);
    if (utf8.size() > 400)
    {
        utf8.resize(400);
    }
    std::string framed;
    framed.reserve(10 + utf8.size() + body.size());
    framed.append(kFileMagic, 8);
    const auto length = static_cast<uint16_t>(utf8.size());
    framed.push_back(static_cast<char>(length >> 8));
    framed.push_back(static_cast<char>(length & 0xff));
    framed.append(utf8);
    framed.append(body);
    return framed;
}

struct FramedFile {
    bool framed = false;
    std::wstring name;
    std::string body;
};

inline FramedFile parse_file(const std::string& bytes)
{
    FramedFile result;
    if (bytes.size() < 10 || bytes.compare(0, 8, kFileMagic, 8) != 0)
    {
        result.body = bytes;
        return result;
    }
    const auto length = static_cast<uint16_t>((static_cast<uint8_t>(bytes[8]) << 8) | static_cast<uint8_t>(bytes[9]));
    if (bytes.size() < 10u + length)
    {
        result.body = bytes;
        return result;
    }
    result.framed = true;
    result.name = utf8_to_wide(bytes.substr(10, length));
    result.body = bytes.substr(10 + length);
    return result;
}

inline bool is_image_name(const std::wstring& name)
{
    std::wstring ext = std::filesystem::path(name).extension().wstring();
    for (wchar_t& ch : ext)
    {
        if (ch >= L'A' && ch <= L'Z')
        {
            ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }
    }
    return ext == L".jpg" || ext == L".jpeg" || ext == L".png" || ext == L".bmp" || ext == L".gif" || ext == L".webp";
}

}

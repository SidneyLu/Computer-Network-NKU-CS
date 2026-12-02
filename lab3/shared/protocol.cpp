#include "protocol.h"

#include <algorithm>
#include <windows.h>

namespace rdt {

const wchar_t* type_name(Type type)
{
    switch (type)
    {
    case Type::Syn:
        return L"SYN";
    case Type::SynAck:
        return L"SYNACK";
    case Type::Ack:
        return L"ACK";
    case Type::Sack:
        return L"SACK";
    case Type::Data:
        return L"DATA";
    case Type::Fin:
        return L"FIN";
    case Type::FinAck:
        return L"FINACK";
    case Type::Rst:
        return L"RST";
    }
    return L"?";
}

uint16_t internet_checksum(const uint8_t* data, std::size_t length)
{
    uint32_t sum = 0;
    std::size_t index = 0;
    for (; index + 1 < length; index += 2)
    {
        sum += (static_cast<uint32_t>(data[index]) << 8) | data[index + 1];
    }
    if (index < length)
    {
        sum += static_cast<uint32_t>(data[index]) << 8;
    }
    while ((sum >> 16) != 0)
    {
        sum = (sum & 0xffffu) + (sum >> 16);
    }
    return static_cast<uint16_t>(~sum);
}

namespace {

void write16(std::vector<uint8_t>& bytes, std::size_t offset, uint16_t value)
{
    bytes[offset] = static_cast<uint8_t>(value >> 8);
    bytes[offset + 1] = static_cast<uint8_t>(value);
}

void write32(std::vector<uint8_t>& bytes, std::size_t offset, uint32_t value)
{
    bytes[offset] = static_cast<uint8_t>(value >> 24);
    bytes[offset + 1] = static_cast<uint8_t>(value >> 16);
    bytes[offset + 2] = static_cast<uint8_t>(value >> 8);
    bytes[offset + 3] = static_cast<uint8_t>(value);
}

uint16_t read16(const uint8_t* data)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(data[0]) << 8) | data[1]);
}

uint32_t read32(const uint8_t* data)
{
    return (static_cast<uint32_t>(data[0]) << 24) | (static_cast<uint32_t>(data[1]) << 16) |
           (static_cast<uint32_t>(data[2]) << 8) | data[3];
}

}  // namespace

std::vector<uint8_t> encode(const Segment& segment)
{
    std::vector<uint8_t> bytes(kHeaderSize + segment.payload.size());
    bytes[0] = kMagic0;
    bytes[1] = kMagic1;
    bytes[2] = kVersion;
    bytes[3] = static_cast<uint8_t>(segment.type);
    write32(bytes, 4, segment.seq);
    write16(bytes, 8, static_cast<uint16_t>(segment.payload.size()));
    write16(bytes, 10, 0);
    if (!segment.payload.empty())
    {
        std::copy(segment.payload.begin(), segment.payload.end(), bytes.begin() + static_cast<std::ptrdiff_t>(kHeaderSize));
    }
    write16(bytes, 10, internet_checksum(bytes.data(), bytes.size()));
    return bytes;
}

bool decode(const uint8_t* data, std::size_t length, Segment& segment)
{
    if (data == nullptr || length < kHeaderSize)
    {
        return false;
    }
    if (data[0] != kMagic0 || data[1] != kMagic1 || data[2] != kVersion)
    {
        return false;
    }
    if (internet_checksum(data, length) != 0)
    {
        return false;
    }
    const uint16_t payload_length = read16(data + 8);
    if (kHeaderSize + payload_length != length || payload_length > kMaxPayload)
    {
        return false;
    }
    segment.type = static_cast<Type>(data[3]);
    segment.seq = read32(data + 4);
    segment.payload.assign(data + kHeaderSize, data + kHeaderSize + payload_length);
    return true;
}

std::wstring utf8_to_wide(const std::string& bytes)
{
    if (bytes.empty())
    {
        return {};
    }
    const int count = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    if (count <= 0)
    {
        return {};
    }
    std::wstring text(static_cast<std::size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), text.data(), count);
    return text;
}

std::string wide_to_utf8(const std::wstring& text)
{
    if (text.empty())
    {
        return {};
    }
    const int count = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (count <= 0)
    {
        return {};
    }
    std::string bytes(static_cast<std::size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), bytes.data(), count, nullptr, nullptr);
    return bytes;
}

}

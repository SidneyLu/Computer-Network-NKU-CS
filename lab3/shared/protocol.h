#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// 可靠传输段。多字节整数使用网络字节序。
//  0  魔数 0x52 'R'
//  1  魔数 0x44 'D'
//  2  版本
//  3  类型
//  4  序号 uint32
//  8  负载长度 uint16
// 10  校验和 uint16，覆盖头部和负载，计算时该字段为 0
// 12  负载

namespace rdt {

constexpr uint8_t kMagic0 = 0x52;
constexpr uint8_t kMagic1 = 0x44;
constexpr uint8_t kVersion = 1;
constexpr std::size_t kHeaderSize = 12;
constexpr std::size_t kMaxPayload = 8192;
constexpr std::size_t kDefaultPayload = 32;
constexpr uint32_t kWindow = 4;
constexpr uint32_t kMaxWindow = 256;
constexpr uint32_t kInitialSeq = 1;
constexpr int kRtoMs = 400;
constexpr int kMaxRetries = 12;
constexpr uint16_t kDefaultPort = 9103;

enum class Type : uint8_t {
    Syn = 1,
    SynAck = 2,
    Ack = 3,
    Sack = 4,
    Data = 5,
    Fin = 6,
    FinAck = 7,
    Rst = 8,
};

struct Segment {
    Type type = Type::Data;
    uint32_t seq = 0;
    std::vector<uint8_t> payload;
};

struct Stats {
    uint32_t data_sent = 0;
    uint32_t retransmitted = 0;
    uint32_t sack_sent = 0;
    uint32_t sack_received = 0;
    uint32_t checksum_dropped = 0;
    uint64_t data_bytes = 0;
    uint64_t elapsed_ms = 0;
};

const wchar_t* type_name(Type type);
std::wstring format_sack_mask(const std::vector<uint8_t>& payload);

uint16_t internet_checksum(const uint8_t* data, std::size_t length);
std::vector<uint8_t> encode(const Segment& segment);
bool decode(const uint8_t* data, std::size_t length, Segment& segment);

std::wstring utf8_to_wide(const std::string& bytes);
std::string wide_to_utf8(const std::wstring& text);

}

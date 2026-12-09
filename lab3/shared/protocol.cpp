#include "protocol.h"

#include <algorithm>
#include <windows.h>

namespace rdt {

// 将段类型枚举转换为用于日志打印的宽字符串名称
const wchar_t* type_name(Type type)
{
    switch (type)
    {
    case Type::Syn:
        return L"SYN";       // 连接建立请求段
    case Type::SynAck:
        return L"SYNACK";    // 连接建立确认段
    case Type::Ack:
        return L"ACK";       // 握手确认段
    case Type::Sack:
        return L"SACK";      // 选择确认段
    case Type::Data:
        return L"DATA";      // 业务数据段
    case Type::Fin:
        return L"FIN";       // 连接关闭请求段
    case Type::FinAck:
        return L"FINACK";    // 连接关闭确认段
    case Type::Rst:
        return L"RST";       // 连接复位段
    }
    return L"?";             // 未知段类型兜底返回
}

// 将 SACK 变长位图负载格式化为紧凑的十六进制字符串（如 0x0、0xE、0x1FF）
std::wstring format_sack_mask(const std::vector<uint8_t>& payload)
{
    std::size_t last = payload.size();
    while (last > 0 && payload[last - 1] == 0)
    {
        --last;
    }
    if (last == 0)
    {
        return L"0x0";
    }
    std::wstring hex = L"0x";
    wchar_t buf[8];
    swprintf_s(buf, L"%X", payload[last - 1]);
    hex += buf;
    for (std::size_t i = last - 1; i > 0; --i)
    {
        swprintf_s(buf, L"%02X", payload[i - 1]);
        hex += buf;
    }
    return hex;
}

// 计算 16 位因特网校验和（反码求和）
uint16_t internet_checksum(const uint8_t* data, std::size_t length)
{
    uint32_t sum = 0;        // 32 位累加器，用于暂存进位
    std::size_t index = 0;   // 当前处理的字节偏移
    for (; index + 1 < length; index += 2)
    {
        // 每两个字节按大端序组成一个 16 位字并累加
        sum += (static_cast<uint32_t>(data[index]) << 8) | data[index + 1];
    }
    if (index < length)
    {
        // 若总字节数为奇数，末尾字节置于高 8 位（低 8 位补 0）参与累加
        sum += static_cast<uint32_t>(data[index]) << 8;
    }
    while ((sum >> 16) != 0)
    {
        // 将高 16 位溢出进位回卷加到低 16 位
        sum = (sum & 0xffffu) + (sum >> 16);
    }
    // 按位取反得到最终 16 位校验和
    return static_cast<uint16_t>(~sum);
}

namespace {

// 以网络字节序（大端序）向缓冲区写入 16 位无符号整数
void write16(std::vector<uint8_t>& bytes, std::size_t offset, uint16_t value)
{
    bytes[offset] = static_cast<uint8_t>(value >> 8);       // 写入高字节
    bytes[offset + 1] = static_cast<uint8_t>(value);        // 写入低字节
}

// 以网络字节序（大端序）向缓冲区写入 32 位无符号整数
void write32(std::vector<uint8_t>& bytes, std::size_t offset, uint32_t value)
{
    bytes[offset] = static_cast<uint8_t>(value >> 24);      // 写入最高字节（24~31位）
    bytes[offset + 1] = static_cast<uint8_t>(value >> 16);  // 写入次高字节（16~23位）
    bytes[offset + 2] = static_cast<uint8_t>(value >> 8);   // 写入次低字节（8~15位）
    bytes[offset + 3] = static_cast<uint8_t>(value);        // 写入最低字节（0~7位）
}

// 从网络字节序（大端序）缓冲区读取 16 位无符号整数
uint16_t read16(const uint8_t* data)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(data[0]) << 8) | data[1]);
}

// 从网络字节序（大端序）缓冲区读取 32 位无符号整数
uint32_t read32(const uint8_t* data)
{
    return (static_cast<uint32_t>(data[0]) << 24) | (static_cast<uint32_t>(data[1]) << 16) |
           (static_cast<uint32_t>(data[2]) << 8) | data[3];
}

}  // namespace

// 将 Segment 结构体编码为包含 12 字节头部与校验和的字节流
std::vector<uint8_t> encode(const Segment& segment)
{
    std::vector<uint8_t> bytes(kHeaderSize + segment.payload.size());  // 分配头部+负载总长度的缓冲区
    bytes[0] = kMagic0;                                                // 字节 0：魔数 'R' (0x52)
    bytes[1] = kMagic1;                                                // 字节 1：魔数 'D' (0x44)
    bytes[2] = kVersion;                                               // 字节 2：协议版本号
    bytes[3] = static_cast<uint8_t>(segment.type);                     // 字节 3：段类型
    write32(bytes, 4, segment.seq);                                    // 字节 4~7：32 位序号
    write16(bytes, 8, static_cast<uint16_t>(segment.payload.size()));  // 字节 8~9：16 位负载长度
    write16(bytes, 10, 0);                                             // 字节 10~11：计算校验和前先置 0
    if (!segment.payload.empty())
    {
        // 将负载数据拷贝至头部之后的偏移处
        std::copy(segment.payload.begin(), segment.payload.end(), bytes.begin() + static_cast<std::ptrdiff_t>(kHeaderSize));
    }
    write16(bytes, 10, internet_checksum(bytes.data(), bytes.size())); // 计算覆盖全段的校验和并回填
    return bytes;
}

// 将收到的原始字节流解码并校验为 Segment 结构体
bool decode(const uint8_t* data, std::size_t length, Segment& segment)
{
    if (data == nullptr || length < kHeaderSize)
    {
        return false;  // 空指针或报文长度不足 12 字节头部，直接丢弃
    }
    if (data[0] != kMagic0 || data[1] != kMagic1 || data[2] != kVersion)
    {
        return false;  // 魔数或协议版本不匹配，直接丢弃
    }
    if (internet_checksum(data, length) != 0)
    {
        return false;  // 含校验和在内的全段反码求和不为 0，说明发生比特差错
    }
    const uint16_t payload_length = read16(data + 8);                  // 读取头部声明的负载长度
    if (kHeaderSize + payload_length != length || payload_length > kMaxPayload)
    {
        return false;  // 声明长度与实际报文长度不符或超出最大负载限制
    }
    segment.type = static_cast<Type>(data[3]);                         // 解析段类型
    segment.seq = read32(data + 4);                                    // 解析 32 位序号
    segment.payload.assign(data + kHeaderSize, data + kHeaderSize + payload_length);  // 拷贝负载字节
    return true;
}

// 将 UTF-8 编码的窄字符串转换为 Windows UTF-16 宽字符串
std::wstring utf8_to_wide(const std::string& bytes)
{
    if (bytes.empty())
    {
        return {};  // 空串直接返回
    }
    // 第一次调用获取转换后所需的宽字符数
    const int count = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    if (count <= 0)
    {
        return {};  // 转换失败返回空串
    }
    std::wstring text(static_cast<std::size_t>(count), L'\0');         // 分配目标宽字符串空间
    MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), text.data(), count);  // 执行实际转换
    return text;
}

// 将 Windows UTF-16 宽字符串转换为 UTF-8 编码的窄字符串
std::string wide_to_utf8(const std::wstring& text)
{
    if (text.empty())
    {
        return {};  // 空串直接返回
    }
    // 第一次调用获取转换后所需的 UTF-8 字节数
    const int count = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (count <= 0)
    {
        return {};  // 转换失败返回空串
    }
    std::string bytes(static_cast<std::size_t>(count), '\0');          // 分配目标字节串空间
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), bytes.data(), count, nullptr, nullptr);  // 执行实际转换
    return bytes;
}

}

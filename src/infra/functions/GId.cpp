//
// Created by Administrator on 2026/11/30.
//
// GId.cpp — GId 的生成 / 文本化 / 解析实现.
//
// 文本形态: "XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX"(可选大括号), 与 Windows
// GUID 字符串一致. 注意 B / C 分量文本化时只取低 16 位(对应 GUID 的 Data2 /
// Data3); D 分量对应 Data4 的前 4 字节, 尾部 12 位十六进制中前 4 位为 D 的
// 高 16 位、次 4 位为 D 的低 16 位(剩余 4 位即 Data4[4..7] 不存储, 与 UE
// FGuid 的 GUID 映射取舍一致). parse 对上述布局与"无连字符 32 位十六进制"
// 两种形态均兼容, 且接受小写十六进制.

#include <infra/functions/GId.hpp>

#include <cstdio>
#include <cstring>
#include <optional>
#include <random>

#ifdef _WIN32
#    include <windows.h>
#    include <objbase.h>
#endif

namespace infra{

GId GId::makeGuid() {
#ifdef _WIN32
    // Windows: 经 CoCreateGuid(ole32)取系统 GUID. 与 UE FGuid 的映射一致 ——
    // D 只保存 Data4 前 4 字节(小端平台即 Data4[0..3]), 后 4 字节不保留.
    GUID SysGuid{};
    if (SUCCEEDED(CoCreateGuid(&SysGuid))) {
        GId Result{SysGuid.Data1, SysGuid.Data2, SysGuid.Data3, 0};
        std::memcpy(&Result.D, SysGuid.Data4, sizeof(Result.D));
        return Result;
    }
    // CoCreateGuid 失败(如 COM 不可用): 落入随机回退, 不返回全零 GUID.
#endif
    // 非 Windows / Windows 失败回退: 以 random_device 填充(无平台
    // uuid_generate 依赖; 熵足够, 碰撞概率可忽略). 后续如需强 UUID 语义
    // 可在此接入各平台的 UUID 库.
    std::random_device Device;
    uint32_t Parts[4]{};
    for (uint32_t &Part : Parts) {
        Part = static_cast<uint32_t>(Device());
    }
    // 文本格式契约: B / C 对应 GUID 的 Data2 / Data3, 只保留低 16 位
    // (toString / parse 的 8-4-4-4-8 布局), 生成侧必须把高 16 位归零,
    // 否则随机值经文本往返会丢失高位(Windows 的 CoCreateGuid 路径天然
    // 满足: Data2/Data3 为 WORD). 其余 96 位熵已足够全局唯一.
    Parts[1] &= 0xFFFFu;
    Parts[2] &= 0xFFFFu;
    // 契约兜底: 全零为"无效"哨兵, 单分量强制置位(概率上不可达, 仅为严谨).
    if ((Parts[0] | Parts[1] | Parts[2] | Parts[3]) == 0) {
        Parts[3] = 1u;
    }
    return GId{Parts[0], Parts[1], Parts[2], Parts[3]};
}

std::string GId::toString(bool WithBraces) const {
    // 8-4-4-4-12 布局: A(8) - B低16(4) - C低16(4) - D高16(4) - D低16(8, 前补零).
    // 尾部后 8 位十六进制即 Data4[4..7], 本类型未存储, 恒输出 0000 占位.
    char Buffer[40];   // 36 字符 + 2 大括号 + '\0' = 39
    if (WithBraces) {
        std::snprintf(Buffer, sizeof(Buffer), "{%08X-%04X-%04X-%04X-%08X}",
                      A, B & 0xFFFFu, C & 0xFFFFu, D >> 16, D & 0xFFFFu);
    } else {
        std::snprintf(Buffer, sizeof(Buffer), "%08X-%04X-%04X-%04X-%08X",
                      A, B & 0xFFFFu, C & 0xFFFFu, D >> 16, D & 0xFFFFu);
    }
    return std::string(Buffer);
}

bool GId::parse(std::string_view Text, GId &OutGuid) {
    // 可选大括号: 必须成对出现, 单边出现视为非法.
    std::string_view Body = Text;
    if (!Body.empty() && Body.front() == '{') {
        if (Body.size() < 2 || Body.back() != '}') {
            return false;
        }
        Body.remove_prefix(1);
        Body.remove_suffix(1);
    } else if (!Body.empty() && Body.back() == '}') {
        return false;
    }

    // 允许三种形态:
    //   * 32 字符带连字符(toString 输出: 8-4-4-4-8, 连字符位于 8/13/18/23);
    //   * 36 字符带连字符(外部完整 GUID: 8-4-4-4-12, 尾部 4 位十六进制仅校验
    //     不存储, 对应 Data4[4..7]);
    //   * 32 字符无连字符(紧凑 8-8-8-8 形态).
    // 其余长度/布局直接拒绝。
    bool Canonical = false;
    if (Body.size() == 32 || Body.size() == 36) {
        Canonical = Body[8] == '-' && Body[13] == '-' && Body[18] == '-' && Body[23] == '-';
        if (!Canonical && Body.size() != 32) {
            return false;   // 36 字符必须带标准连字符布局
        }
    } else {
        return false;
    }

    // 小写/大写十六进制均可; 任一字符非法即失败.
    const auto ParseHex = [](std::string_view S) -> std::optional<uint32_t> {
        uint32_t Value = 0;
        for (const char C : S) {
            Value <<= 4;
            if (C >= '0' && C <= '9') {
                Value |= static_cast<uint32_t>(C - '0');
            } else if (C >= 'a' && C <= 'f') {
                Value |= static_cast<uint32_t>(C - 'a' + 10);
            } else if (C >= 'A' && C <= 'F') {
                Value |= static_cast<uint32_t>(C - 'A' + 10);
            } else {
                return std::nullopt;
            }
        }
        return Value;
    };

    GId Parsed;
    if (Canonical) {
        // 公共段: A[0,8) B[9,13) C[14,18) T0[19,23); 末段 8 字符 [24,32)
        // 为 toString 布局(高 4 位 hex 恒 0, 低 4 位 = D 低 16 位);
        // 36 字符形态额外带 T2[32,36)(Data4[4..7], 仅校验不存储).
        const auto PA = ParseHex(Body.substr(0, 8));
        const auto PB = ParseHex(Body.substr(9, 4));
        const auto PC = ParseHex(Body.substr(14, 4));
        const auto T0 = ParseHex(Body.substr(19, 4));
        const auto T1 = ParseHex(Body.substr(24, 8));
        if (!PA || !PB || !PC || !T0 || !T1) {
            return false;
        }
        if (Body.size() == 36) {
            const auto T2 = ParseHex(Body.substr(32, 4));   // 仅校验
            if (!T2) {
                return false;
            }
        }
        Parsed.A = *PA;
        Parsed.B = *PB;
        Parsed.C = *PC;
        Parsed.D = (*T0 << 16) | (*T1 & 0xFFFFu);
    } else {
        // 紧凑形态: A[0,8) B[8,12) C[12,16) D[16,24); [24,32) 必须为合法十六进制
        // (与 toString 的 8-4-4-4-12 布局不同, 兼容外部 8-8-8-8 文本).
        const auto PA = ParseHex(Body.substr(0, 8));
        const auto PB = ParseHex(Body.substr(8, 8));
        const auto PC = ParseHex(Body.substr(16, 8));
        const auto PD = ParseHex(Body.substr(24, 8));
        if (!PA || !PB || !PC || !PD) {
            return false;
        }
        Parsed.A = *PA;
        Parsed.B = *PB;
        Parsed.C = *PC;
        Parsed.D = *PD;
    }

    OutGuid = Parsed;   // 仅在整体成功时写入, 失败路径保持 OutGuid 不变
    return true;
}

} // namespace infra

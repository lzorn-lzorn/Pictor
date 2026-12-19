// ============================================================================
// ShaderLibrary.cpp — 着色器模块缓存(按 名称 × 阶段 在目标设备上创建)
// ============================================================================
//
// get(): 命中缓存直接返回; 未命中则在内建登记表(builtinShaders)中找同
// (Name, Stage) 项, 经 Device.createShader 创建模块并缓存。
// 内容哈希用 FNV-1a 64 对嵌入 SPIR-V 字节现算(内建字节编译期不变,
// 计算成本一次)。设备失效路径见 invalidateDeviceResources()。

#include <mirfak/shaders/ShaderLibrary.hpp>

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace pictor::mirfak::shaders {

namespace {

// FNV-1a 64 位哈希(offset basis / prime 为规范常数)。
constexpr uint64_t Fnv1a64(std::span<std::byte const> Bytes) noexcept
{
    uint64_t Hash = 14695981039346656037ull;
    for (std::byte const Byte : Bytes) {
        Hash = (Hash ^ static_cast<uint64_t>(std::to_integer<uint8_t>(Byte))) * 1099511628211ull;
    }
    return Hash;
}

} // namespace

ShaderLibrary::~ShaderLibrary() = default;

size_t ShaderLibrary::KeyHasher::operator()(Key const& K) const noexcept
{
    // 名称哈希异或阶段: 简单且与 operator== 一致的键哈希。
    return std::hash<std::string_view>{}(K.Name) ^ static_cast<size_t>(K.Stage);
}

std::shared_ptr<rhi::RShader> ShaderLibrary::get(rhi::RDevice& Device,
                                                  std::string_view Name,
                                                  rhi::EShaderStage_t Stage)
{
    Key const Lookup{ std::string(Name), static_cast<uint8_t>(Stage) };

    // 1) 命中缓存
    auto const It = Cache.find(Lookup);
    if (It != Cache.end()) {
        return It->second;
    }

    // 2) 未命中: 查内建登记表
    BuiltinShader const* Found = nullptr;
    for (BuiltinShader const& Builtin : builtinShaders()) {
        if (Builtin.Name == Name && Builtin.Stage == Stage) {
            Found = &Builtin;
            break;
        }
    }
    if (!Found) {
        return nullptr;
    }

    // 3) 在目标设备上创建模块(失败不缓存, 每次调用重试)
    rhi::ShaderDescriptor Desc;
    Desc.Stage             = Stage;
    Desc.Binary.Format     = rhi::EShaderBinaryFormat::SPIRV;
    Desc.Binary.Data.assign(Found->Spv.begin(), Found->Spv.end());
    Desc.EntryPoint        = std::string(Found->EntryPoint);
    Desc.ContentHash       = Fnv1a64(Found->Spv);
    Desc.DebugName         = std::string(Name);

    std::shared_ptr<rhi::RShader> Shader = Device.createShader(Desc);
    if (!Shader) {
        return nullptr;
    }

    Cache.emplace(Lookup, Shader);
    return Shader;
}

void ShaderLibrary::invalidateDeviceResources() noexcept
{
    // 清空设备模块缓存; 内建嵌入字节保留(见 ShaderSources.cpp)。
    Cache.clear();
}

} // namespace pictor::mirfak::shaders

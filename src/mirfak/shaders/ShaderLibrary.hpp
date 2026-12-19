#pragma once
// ============================================================================
// ShaderLibrary.hpp — 着色器模块缓存
// ============================================================================
//
// 内建着色器(HLSL → DXC → SPIR-V → 头嵌入, 见 cmake/MirfakShaders.cmake)
// 在此登记, 经 get() 在目标设备上创建并缓存 rhi::RShader。
// 热重载: 后续里程碑由文件监听驱动 reload(); 接口预留按名字重编译点。
// 设备失效: invalidateDeviceResources() 清空模块缓存(嵌入字节不受影响)。

#include <infra/rhi/Rhi.hpp>

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

namespace pictor::mirfak::shaders {

struct BuiltinShader
{
    std::string_view Name;
    rhi::EShaderStage_t Stage;
    std::span<std::byte const> Spv;
    std::string_view EntryPoint{"main"};
};

class ShaderLibrary
{
public:
    ShaderLibrary() = default;
    ~ShaderLibrary();

    ShaderLibrary(ShaderLibrary const&) = delete;
    ShaderLibrary& operator=(ShaderLibrary const&) = delete;

    /** @brief 全部内建着色器登记(编译期嵌入字节)。 */
    [[nodiscard]] static std::span<BuiltinShader const> builtinShaders();

    /**
     * @brief 取(或创建并缓存)指定着色器模块。
     * @return 设备创建失败返回 nullptr。
     */
    [[nodiscard]] std::shared_ptr<rhi::RShader> get(rhi::RDevice& Device,
                                                    std::string_view Name,
                                                    rhi::EShaderStage_t Stage);

    /** @brief 设备失效: 清空模块缓存(嵌入字节保留)。 */
    void invalidateDeviceResources() noexcept;

private:
    struct Key
    {
        std::string Name;
        uint8_t Stage{0};

        bool operator==(Key const&) const noexcept = default;
    };

    struct KeyHasher
    {
        size_t operator()(Key const& K) const noexcept;
    };

    std::unordered_map<Key, std::shared_ptr<rhi::RShader>, KeyHasher> Cache;
};

} // namespace pictor::mirfak::shaders

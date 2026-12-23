#pragma once
// ============================================================================
// ShaderLibrary.hpp — 着色器模块缓存
// ============================================================================
//
// 内建着色器(HLSL → DXC → SPIR-V → 头嵌入, 见 cmake/MirfakShaders.cmake)
// 在此登记, 经 get() 在目标设备上创建并缓存 rhi::RShader。
// 热重载: reloadFromDisk() 按 <名称>.<阶段>.spv 命名约定扫描磁盘目录,
// 内容哈希(FNV-1a 64)与当前缓存(或嵌入字节)比对后重建并替换模块;
// pollHotReload() 先比对目录最新 mtime, 有变化才重载(供帧循环轮询)。
// 设备失效: invalidateDeviceResources() 清空模块缓存(嵌入字节不受影响)。

#include <infra/rhi/Rhi.hpp>

#include <cstdint>
#include <filesystem>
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

    /**
     * @brief 热重载: 扫描 Directory 下 <名称>.<阶段>.spv(如 scene_unlit.vert.spv;
     *        命名由内建登记表的名字 + 阶段枚举映射, 见 ShaderSources.cpp),
     *        内容哈希(FNV-1a 64, 与模块创建时一致)与当前缓存比对 —— 缓存缺失
     *        时与嵌入字节比对; 不同的条目用文件字节经 Device.createShader
     *        重建并替换缓存。
     *        旧模块释放: Fence 非空时经 Device.deferRelease 登记延迟释放(实际
     *        回收由调用方驱动的 collectDeferredReleases 完成); 为空时直接析构
     *        —— 当前引擎线程模型下安全(所有管线创建/录制串行于录制线程,
     *        Vulkan 管线创建完成后不再引用 VkShaderModule), 见 .cpp 注释。
     * @return 是否有至少一个模块被替换(全部失败返回 false)。
     */
    [[nodiscard]] bool reloadFromDisk(rhi::RDevice& Device, std::string_view Directory,
                                      std::shared_ptr<rhi::RFence> const& Fence = nullptr);

    /**
     * @brief 轮询热重载: 比对 Directory 下 *.spv 的最新修改时间(std::filesystem),
     *        相对上次轮询有变化才执行 reloadFromDisk(避免逐帧全量读盘)。
     *        目录不存在/无 .spv 时静默返回 false。
     */
    [[nodiscard]] bool pollHotReload(rhi::RDevice& Device, std::string_view Directory,
                                     std::shared_ptr<rhi::RFence> const& Fence = nullptr);

private:
    struct Key
    {
        std::string Name;
        // 修复 M3: 阶段为位掩码枚举(RayGeneration = 256), uint8_t 会截断为 0
        // 与 Vertex 键冲突(不同阶段模块互相顶替缓存)。
        uint32_t Stage{0};

        bool operator==(Key const&) const noexcept = default;
    };

    struct KeyHasher
    {
        size_t operator()(Key const& K) const noexcept;
    };

    std::unordered_map<Key, std::shared_ptr<rhi::RShader>, KeyHasher> Cache;

    // ---- 热重载轮询状态(仅轮询线程访问; 与 get()/reload 的录制线程串行) ----
    std::filesystem::file_time_type LastHotReloadWriteTime{};
    bool                              HotReloadTimeValid{false};
};

} // namespace pictor::mirfak::shaders

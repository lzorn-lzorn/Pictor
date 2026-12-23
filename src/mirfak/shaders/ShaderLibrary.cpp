// ============================================================================
// ShaderLibrary.cpp — 着色器模块缓存(按 名称 × 阶段 在目标设备上创建)
// ============================================================================
//
// get(): 命中缓存直接返回; 未命中则在内建登记表(builtinShaders)中找同
// (Name, Stage) 项, 经 Device.createShader 创建模块并缓存。
// 内容哈希用 FNV-1a 64 对嵌入 SPIR-V 字节现算(内建字节编译期不变,
// 计算成本一次)。设备失效路径见 invalidateDeviceResources()。
//
// 热重载(P2):
//   reloadFromDisk() —— 按 <名称>.<阶段>.spv 命名约定(见 StageFileExt)扫描
//   目录; 文件内容哈希与当前缓存条目(RShader::getContentHash)比对, 缓存
//   缺失时与嵌入字节比对; 不同则 createShader 重建并替换。旧模块释放:
//      * 有 fence: 经 Device.deferRelease 登记延迟释放 —— 实际回收由调用方
//        驱动的 collectDeferredReleases() 完成(引擎侧目前由集成方在帧循环
//        或设备销毁路径调用, 见 VulkanDevice::collectDeferredReleases);
//      * 无 fence(RhiSystem 槽位 fence 未对外暴露时的默认路径): 直接析构
//        旧模块。风险说明: 严格而言需等旧模块不再被在途帧引用; 当前引擎
//        线程模型下全部管线创建与录制串行于录制线程, 且 Vulkan 规范允许
//        管线创建完成后销毁其 VkShaderModule(管线不再引用模块), 因此直接
//        析构是安全的 —— 若未来引入并行管线创建, 此路径需改为强制 fence。
//   pollHotReload() —— 先比对目录下 *.spv 的最新 mtime, 有变化才执行
//   reloadFromDisk(避免逐帧全量读盘)。热重载只读 .spv, 不引入 DXC 依赖。
//
// 线程契约: get()/reloadFromDisk()/pollHotReload() 均由录制线程(渲染线程)
// 串行调用, Cache 不加锁(与既有 get() 契约一致)。

#include <mirfak/shaders/ShaderLibrary.hpp>

#include <infra/logger/Logger.hpp>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace pictor::mirfak::shaders {

DECLARE_LOG_CATEGORY(LogShaderLibrary, "#16A085");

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

// 阶段 → 磁盘文件扩展名(热重载命名约定 <名称>.<阶段>.spv)。
constexpr std::string_view StageFileExt(rhi::EShaderStage_t Stage) noexcept
{
    switch (Stage) {
    case rhi::EShaderStage_t::Vertex:         return "vert";
    case rhi::EShaderStage_t::Pixel:          return "frag";
    case rhi::EShaderStage_t::Compute:        return "comp";
    case rhi::EShaderStage_t::Geometry:       return "geom";
    case rhi::EShaderStage_t::TessControl:    return "tesc";
    case rhi::EShaderStage_t::TessEvaluation: return "tese";
    case rhi::EShaderStage_t::Mesh:           return "mesh";
    case rhi::EShaderStage_t::Task:           return "task";
    case rhi::EShaderStage_t::RayGeneration:  return "rgen";
    case rhi::EShaderStage_t::AnyHit:         return "rahit";
    case rhi::EShaderStage_t::ClosestHit:     return "rchit";
    case rhi::EShaderStage_t::Miss:           return "rmiss";
    case rhi::EShaderStage_t::Intersection:   return "rint";
    case rhi::EShaderStage_t::Callable:       return "rcall";
    }
    return {};
}

// 读文件为字节向量; 失败/长度非 4 倍数(SPIR-V word)返回 nullopt。
std::optional<std::vector<std::byte>> ReadSpvFile(std::filesystem::path const& Path)
{
    std::ifstream In(Path, std::ios::binary);
    if (!In) {
        return std::nullopt;
    }
    In.seekg(0, std::ios::end);
    std::streamoff const Size = In.tellg();
    In.seekg(0, std::ios::beg);
    if (Size < 20 || Size % 4 != 0) {   // SPIR-V 头部 5 word + word 对齐
        return std::nullopt;
    }
    std::vector<std::byte> Bytes(static_cast<size_t>(Size));
    In.read(reinterpret_cast<char*>(Bytes.data()), Size);
    if (!In) {
        return std::nullopt;
    }
    return Bytes;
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
    // 修复 M3: Stage 键字段为 uint32_t(位掩码不截断; RayGeneration=256)。
    Key const Lookup{ std::string(Name), static_cast<uint32_t>(Stage) };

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
    // 热重载轮询的 mtime 状态保留: 下次 poll 即便目录无变化也会与
    // "缓存缺失 → 嵌入字节"比对, 由哈希相等自然跳过, 语义不变。
    Cache.clear();
}

bool ShaderLibrary::reloadFromDisk(rhi::RDevice& Device, std::string_view Directory,
                                   std::shared_ptr<rhi::RFence> const& Fence)
{
    bool AnyReloaded = false;
    std::filesystem::path const Dir(Directory);

    for (BuiltinShader const& Builtin : builtinShaders()) {
        std::string_view const Ext = StageFileExt(Builtin.Stage);
        if (Ext.empty()) {
            continue;   // 该阶段无文件命名约定(内建表理论上不会出现)
        }

        std::filesystem::path const Path =
            Dir / (std::string(Builtin.Name) + "." + std::string(Ext) + ".spv");
        std::optional<std::vector<std::byte>> const Bytes = ReadSpvFile(Path);
        if (!Bytes) {
            continue;   // 文件缺失/损坏: 保持当前缓存(嵌入字节兜底)
        }

        uint64_t const DiskHash = Fnv1a64(*Bytes);
        Key const Lookup{ std::string(Builtin.Name), static_cast<uint32_t>(Builtin.Stage) };

        // 当前内容: 缓存命中取模块哈希; 未命中与嵌入字节比对(磁盘改了嵌入
        // 字节就"过期", 直接按磁盘内容预填缓存)。
        uint64_t CurrentHash = Fnv1a64(Builtin.Spv);
        std::shared_ptr<rhi::RShader> OldShader;
        auto const It = Cache.find(Lookup);
        if (It != Cache.end()) {
            OldShader = It->second;
            CurrentHash = It->second->getContentHash();
        }
        if (DiskHash == CurrentHash) {
            continue;   // 内容一致: 无需重建
        }

        rhi::ShaderDescriptor Desc;
        Desc.Stage         = Builtin.Stage;
        Desc.Binary.Format = rhi::EShaderBinaryFormat::SPIRV;
        Desc.Binary.Data   = *Bytes;
        Desc.EntryPoint    = std::string(Builtin.EntryPoint);
        Desc.ContentHash   = DiskHash;
        Desc.DebugName     = std::string(Builtin.Name) + ".hotreload";

        std::shared_ptr<rhi::RShader> NewShader = Device.createShader(Desc);
        if (!NewShader) {
            LOG_ERROR(LogShaderLibrary, "热重载: {}({}) 模块重建失败, 保留旧模块",
                      Builtin.Name, Ext);
            continue;   // 保留旧缓存, 下次轮询重试
        }

        if (It != Cache.end()) {
            // 旧模块释放: 有 fence 走 deferRelease(见文件头注释); 无 fence
            // 直接析构 —— 录制线程串行 + Vulkan 管线不引用模块, 安全。
            if (Fence && Device.deferRelease(std::static_pointer_cast<void>(OldShader), Fence)) {
                LOG_DEBUG(LogShaderLibrary, "热重载: {}({}) 旧模块已登记延迟释放",
                          Builtin.Name, Ext);
            } else {
                OldShader.reset();
            }
            It->second = std::move(NewShader);
        } else {
            Cache.emplace(Lookup, std::move(NewShader));
        }

        LOG_INFO(LogShaderLibrary, "热重载: {}({}) 已重建并替换缓存",
                 Builtin.Name, Ext);
        AnyReloaded = true;
    }
    return AnyReloaded;
}

bool ShaderLibrary::pollHotReload(rhi::RDevice& Device, std::string_view Directory,
                                  std::shared_ptr<rhi::RFence> const& Fence)
{
    std::error_code Ec;
    std::filesystem::path const Dir(Directory);
    if (!std::filesystem::is_directory(Dir, Ec)) {
        return false;   // 目录不存在: 静默跳过(禁用/未拷贝场景)
    }

    // 目录下 *.spv 的最新修改时间。
    std::filesystem::file_time_type Newest{};
    bool FoundAny = false;
    std::filesystem::directory_iterator It(Dir, Ec);
    std::filesystem::directory_iterator const End;
    for (; !Ec && It != End; It.increment(Ec)) {
        if (It->path().extension() != ".spv") {
            continue;
        }
        std::error_code TEc;
        auto const T = It->last_write_time(TEc);
        if (TEc) {
            continue;
        }
        if (!FoundAny || T > Newest) {
            Newest = T;
            FoundAny = true;
        }
    }
    if (!FoundAny) {
        return false;   // 目录里没有 .spv
    }
    // 评审修复: 同时间戳写入(文件拷贝保留 mtime/编辑快于时间戳分辨率)必须
    // 继续走到 reloadFromDisk —— 其逐模块内容哈希比对保证内容未变时零开销
    // 跳过, 内容已变则正确重建。此前 <= 直接返回, 漏检同时间戳新内容。
    if (HotReloadTimeValid && Newest < LastHotReloadWriteTime) {
        return false;   // 相对上次轮询变旧(不常见): 跳过
    }
    LastHotReloadWriteTime = Newest;
    HotReloadTimeValid = true;
    return reloadFromDisk(Device, Directory, Fence);
}

} // namespace pictor::mirfak::shaders

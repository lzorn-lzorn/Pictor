// ============================================================================
// AssetCodec.cpp — 解码器注册表实现 + 内置 Font codec
// ============================================================================
//
// 注册表是函数局部静态单例: 首次访问时注册内置 Font codec, 之后只读;
// 无静态初始化顺序问题。Font 解码 = FontFile.hpp 的格式识别 + 结构校验,
// 编码 = 原样回吐字体文件字节(封装层不做字体再编码)。

#include <infra/asset/AssetCodec.hpp>

#include <infra/asset/FontFile.hpp>

#include <utility>

namespace infra::asset {

namespace {

/**
 * @brief 内置 Font 解码器: 负载必须是结构完整的字体容器(见 FontFile.hpp)。
 */
class FontAssetCodec final : public IAssetCodec {
public:
    std::expected<infra::Any, std::string> decode(Asset const& InAsset) override
    {
        auto Font = loadFontFromMemory(std::span<uint8_t const>(
            reinterpret_cast<uint8_t const*>(InAsset.bytes().data()), InAsset.bytes().size()));
        if (!Font) {
            return std::unexpected(std::move(Font.error()));
        }
        return infra::Any(std::in_place_type_t<FontFile>(), std::move(*Font));
    }

    std::expected<std::vector<std::byte>, std::string>
    encode(infra::Any const& Native) override
    {
        FontFile const* Font = Native.castPtr<FontFile>();
        if (!Font) {
            return std::unexpected("font encode: native object is not a FontFile");
        }
        std::vector<std::byte> Out;
        Out.reserve(Font->Bytes.size());
        for (uint8_t B : Font->Bytes) {
            Out.push_back(static_cast<std::byte>(B));
        }
        return Out;
    }
};

} // namespace

AssetCodecRegistry& AssetCodecRegistry::instance() noexcept
{
    static AssetCodecRegistry Registry;   // 私有默认构造: 成员函数可访问
    static bool const BuiltinRegistered = [&] {
        Registry.registerCodec(EAssetType::Font, std::make_unique<FontAssetCodec>());
        return true;
    }();
    (void)BuiltinRegistered;
    return Registry;
}

bool AssetCodecRegistry::registerCodec(EAssetType Type, std::unique_ptr<IAssetCodec> Codec)
{
    if (!Codec || Codecs_.contains(Type)) {
        return false;
    }
    Codecs_.emplace(Type, std::move(Codec));
    return true;
}

IAssetCodec* AssetCodecRegistry::find(EAssetType Type) noexcept
{
    auto const It = Codecs_.find(Type);
    return It == Codecs_.end() ? nullptr : It->second.get();
}

} // namespace infra::asset

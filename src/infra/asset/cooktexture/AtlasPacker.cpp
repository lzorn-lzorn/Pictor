// ============================================================================
// AtlasPacker.cpp — 确定性图集打包实现
// ============================================================================
//
// 实现要点:
//   * 排序键: (面积降序, 名称升序), 全序无歧义 → 打包结果逐字节确定;
//   * 货架: 行高 = 行内最大槽位高(内容 + 2*Padding), 槽位宽超出剩余时换行,
//     累计高度超出 MaxHeight 报错; 槽位尺寸用 uint64 防溢出;
//   * Extrude: 槽位内逐像素钳制采样(内容坐标 clamp 到边缘);
//   * 序列化经 infra::getEngineFor(ESerdeBackend::Binary), 字段序固定。

#include <infra/asset/cooktexture/AtlasPacker.hpp>

#include <infra/serde/SerdeEngineFactory.hpp>

#include <algorithm>
#include <cstring>
#include <numeric>
#include <string_view>
#include <utility>

namespace infra::cooktexture {

namespace {

/** @brief 槽位(含 Padding)内的内容左上角与尺寸。 */
struct PlacedSlot {
    uint32_t X{0};       ///< 内容左上角 X
    uint32_t Y{0};       ///< 内容左上角 Y
    uint32_t Width{0};
    uint32_t Height{0};
    size_t SourceIndex{0}; ///< 排序后的源图像下标
};

/** @brief 从对象 ADT 读非负整数字段(int/uint 均接受)。 */
[[nodiscard]] std::expected<uint64_t, std::string>
readAdtUint(SerdeADT const& Value, std::string_view FieldName)
{
    if (Value.isUint()) {
        return Value.asUint();
    }
    if (Value.isInt()) {
        int64_t const Signed = Value.asInt();
        if (Signed < 0) {
            return std::unexpected("cooktexture: field '" + std::string(FieldName)
                                   + "' must be non-negative");
        }
        return static_cast<uint64_t>(Signed);
    }
    return std::unexpected("cooktexture: field '" + std::string(FieldName)
                           + "' must be an integer");
}

} // namespace

// ========================= 打包 =========================

std::expected<AtlasImage, std::string> packAtlas(
    std::vector<std::pair<std::string, ImageBuffer>> const& Images,
    AtlasPackOptions const& Options)
{
    if (Options.MaxWidth == 0 || Options.MaxHeight == 0) {
        return std::unexpected("cooktexture: packAtlas: MaxWidth/MaxHeight must be > 0");
    }
    if (Images.empty()) {
        return AtlasImage{};
    }

    // 输入校验 + 名称查重
    for (auto const& [Name, Image] : Images) {
        if (Image.Width == 0 || Image.Height == 0
            || Image.Pixels.size() != static_cast<uint64_t>(Image.Width) * Image.Height * 4) {
            return std::unexpected("cooktexture: packAtlas: invalid image '" + Name + "'");
        }
    }
    for (size_t A = 0; A < Images.size(); ++A) {
        for (size_t B = A + 1; B < Images.size(); ++B) {
            if (Images[A].first == Images[B].first) {
                return std::unexpected("cooktexture: packAtlas: duplicate image name '"
                                       + Images[A].first + "'");
            }
        }
    }

    // 确定性排序: 面积降序, 名称升序
    std::vector<size_t> Order(Images.size());
    std::iota(Order.begin(), Order.end(), size_t{0});
    std::sort(Order.begin(), Order.end(), [&Images](size_t A, size_t B) {
        uint64_t const AreaA =
            static_cast<uint64_t>(Images[A].second.Width) * Images[A].second.Height;
        uint64_t const AreaB =
            static_cast<uint64_t>(Images[B].second.Width) * Images[B].second.Height;
        if (AreaA != AreaB) {
            return AreaA > AreaB;
        }
        return Images[A].first < Images[B].first;
    });

    // 货架放置
    uint64_t const Padding = Options.Padding;
    uint64_t CursorX = 0;
    uint64_t CursorY = 0;
    uint64_t RowHeight = 0;
    uint64_t AtlasWidth = 0;
    std::vector<PlacedSlot> Placed;
    Placed.reserve(Images.size());
    for (size_t const SourceIndex : Order) {
        ImageBuffer const& Image = Images[SourceIndex].second;
        uint64_t const SlotW = Image.Width + 2 * Padding;
        uint64_t const SlotH = Image.Height + 2 * Padding;
        if (SlotW > Options.MaxWidth || SlotH > Options.MaxHeight) {
            return std::unexpected("cooktexture: packAtlas: image '" + Images[SourceIndex].first
                                   + "' exceeds atlas limits");
        }
        if (CursorX > 0 && CursorX + SlotW > Options.MaxWidth) {
            CursorY += RowHeight;
            CursorX = 0;
            RowHeight = 0;
        }
        if (CursorY + SlotH > Options.MaxHeight) {
            return std::unexpected("cooktexture: packAtlas: atlas height exceeded");
        }
        Placed.push_back(PlacedSlot{
            static_cast<uint32_t>(CursorX + Padding),
            static_cast<uint32_t>(CursorY + Padding),
            Image.Width, Image.Height, SourceIndex});
        CursorX += SlotW;
        RowHeight = (std::max)(RowHeight, SlotH);
        AtlasWidth = (std::max)(AtlasWidth, CursorX);
    }

    AtlasImage Out;
    Out.Width = static_cast<uint32_t>(AtlasWidth);
    Out.Height = static_cast<uint32_t>(CursorY + RowHeight);
    Out.Rgba.assign(static_cast<size_t>(Out.Width) * Out.Height * 4, 0);

    auto CopyPixel = [&Out](uint32_t X, uint32_t Y, uint8_t const* Source) {
        std::memcpy(Out.Rgba.data() + (static_cast<size_t>(Y) * Out.Width + X) * 4, Source, 4);
    };

    for (PlacedSlot const& Slot : Placed) {
        ImageBuffer const& Image = Images[Slot.SourceIndex].second;
        uint64_t const P = Padding;
        if (Options.Extrude) {
            // 整个槽位(含边框)钳制采样复制: 边框像素 = 最近的内容边缘像素
            for (uint64_t Dy = 0; Dy < Slot.Height + 2 * P; ++Dy) {
                int64_t const Sy = static_cast<int64_t>(
                    (std::min)((std::max)(Dy, P), Slot.Height + P - 1) - P);
                for (uint64_t Dx = 0; Dx < Slot.Width + 2 * P; ++Dx) {
                    int64_t const Sx = static_cast<int64_t>(
                        (std::min)((std::max)(Dx, P), Slot.Width + P - 1) - P);
                    CopyPixel(static_cast<uint32_t>(Slot.X - P + Dx),
                              static_cast<uint32_t>(Slot.Y - P + Dy),
                              Image.Pixels.data()
                                  + (static_cast<size_t>(Sy) * Slot.Width + Sx) * 4);
                }
            }
        }
        else {
            for (uint32_t Row = 0; Row < Slot.Height; ++Row) {
                std::memcpy(Out.Rgba.data()
                                + (static_cast<size_t>(Slot.Y + Row) * Out.Width + Slot.X) * 4,
                            Image.Pixels.data() + static_cast<size_t>(Row) * Slot.Width * 4,
                            static_cast<size_t>(Slot.Width) * 4);
            }
        }
        Out.Regions.push_back(AtlasRegion{
            Images[Slot.SourceIndex].first, Slot.X, Slot.Y, Slot.Width, Slot.Height});
    }

    return Out;
}

// ========================= 序列化 =========================

std::expected<std::vector<std::byte>, std::string> serializeAtlas(AtlasImage const& Atlas)
{
    if (Atlas.Width == 0 || Atlas.Height == 0
        || Atlas.Rgba.size() != static_cast<uint64_t>(Atlas.Width) * Atlas.Height * 4) {
        return std::unexpected("cooktexture: serializeAtlas: atlas size/pixel mismatch");
    }
    for (AtlasRegion const& Region : Atlas.Regions) {
        if (static_cast<uint64_t>(Region.X) + Region.Width > Atlas.Width
            || static_cast<uint64_t>(Region.Y) + Region.Height > Atlas.Height) {
            return std::unexpected("cooktexture: serializeAtlas: region '" + Region.Name
                                   + "' out of atlas bounds");
        }
    }

    SerdeArray RegionsArray;
    RegionsArray.reserve(Atlas.Regions.size());
    for (AtlasRegion const& Region : Atlas.Regions) {
        SerdeObject RegionObject;
        RegionObject.emplace_back("name", SerdeADT{Region.Name});
        RegionObject.emplace_back("x", SerdeADT{static_cast<uint64_t>(Region.X)});
        RegionObject.emplace_back("y", SerdeADT{static_cast<uint64_t>(Region.Y)});
        RegionObject.emplace_back("w", SerdeADT{static_cast<uint64_t>(Region.Width)});
        RegionObject.emplace_back("h", SerdeADT{static_cast<uint64_t>(Region.Height)});
        RegionsArray.emplace_back(SerdeADT{std::move(RegionObject)});
    }

    SerdeBinary RgbaBytes(Atlas.Rgba.size());
    std::memcpy(RgbaBytes.data(), Atlas.Rgba.data(), Atlas.Rgba.size());

    SerdeObject Object;
    Object.emplace_back("w", SerdeADT{static_cast<uint64_t>(Atlas.Width)});
    Object.emplace_back("h", SerdeADT{static_cast<uint64_t>(Atlas.Height)});
    Object.emplace_back("rgba", SerdeADT{std::move(RgbaBytes)});
    Object.emplace_back("regions", SerdeADT{std::move(RegionsArray)});
    SerdeADT Adt{std::move(Object)};

    SerdeEngine* Engine = getEngineFor(ESerdeBackend::Binary);
    if (Engine == nullptr) {
        return std::unexpected("cooktexture: binary serde backend unavailable");
    }
    return Engine->serializeBytes(Adt);
}

std::expected<AtlasImage, std::string> deserializeAtlas(std::span<std::byte const> Bytes)
{
    SerdeEngine* Engine = getEngineFor(ESerdeBackend::Binary);
    if (Engine == nullptr) {
        return std::unexpected("cooktexture: binary serde backend unavailable");
    }
    std::expected<SerdeADT, std::string> Parsed = Engine->parseBytes(Bytes);
    if (!Parsed) {
        return std::unexpected(std::move(Parsed.error()));
    }
    auto const* ObjectPtr = Parsed->tryAs<std::unique_ptr<SerdeObject>>();
    if (ObjectPtr == nullptr || *ObjectPtr == nullptr) {
        return std::unexpected("cooktexture: deserializeAtlas: expected object");
    }
    SerdeObject const& Object = **ObjectPtr;

    uint64_t Width = 0;
    uint64_t Height = 0;
    SerdeBinary const* Rgba = nullptr;
    SerdeArray const* Regions = nullptr;
    for (auto const& [Key, Value] : Object) {
        if (Key == "w") {
            std::expected<uint64_t, std::string> Read = readAdtUint(Value, "w");
            if (!Read) {
                return std::unexpected(std::move(Read.error()));
            }
            Width = *Read;
        }
        else if (Key == "h") {
            std::expected<uint64_t, std::string> Read = readAdtUint(Value, "h");
            if (!Read) {
                return std::unexpected(std::move(Read.error()));
            }
            Height = *Read;
        }
        else if (Key == "rgba") {
            Rgba = Value.tryAs<SerdeBinary>();
            if (Rgba == nullptr) {
                return std::unexpected("cooktexture: deserializeAtlas: field 'rgba' must be binary");
            }
        }
        else if (Key == "regions") {
            auto const* RegionsPtr = Value.tryAs<std::unique_ptr<SerdeArray>>();
            if (RegionsPtr == nullptr || *RegionsPtr == nullptr) {
                return std::unexpected("cooktexture: deserializeAtlas: field 'regions' must be array");
            }
            Regions = (*RegionsPtr).get();
        }
    }
    if (Rgba == nullptr || Regions == nullptr) {
        return std::unexpected("cooktexture: deserializeAtlas: missing field 'rgba' or 'regions'");
    }
    constexpr uint64_t MaxDimension = 1u << 15;
    if (Width == 0 || Height == 0 || Width > MaxDimension || Height > MaxDimension) {
        return std::unexpected("cooktexture: deserializeAtlas: dimensions out of range");
    }
    if (Rgba->size() != Width * Height * 4) {
        return std::unexpected("cooktexture: deserializeAtlas: rgba size mismatch");
    }

    AtlasImage Out;
    Out.Width = static_cast<uint32_t>(Width);
    Out.Height = static_cast<uint32_t>(Height);
    Out.Rgba.resize(Rgba->size());
    std::memcpy(Out.Rgba.data(), Rgba->data(), Rgba->size());
    Out.Regions.reserve(Regions->size());
    for (SerdeADT const& RegionValue : *Regions) {
        auto const* RegionPtr = RegionValue.tryAs<std::unique_ptr<SerdeObject>>();
        if (RegionPtr == nullptr || *RegionPtr == nullptr) {
            return std::unexpected("cooktexture: deserializeAtlas: region must be object");
        }
        SerdeObject const& RegionObject = **RegionPtr;
        AtlasRegion Region;
        bool HasName = false;
        bool HasX = false, HasY = false, HasW = false, HasH = false;
        for (auto const& [Key, Value] : RegionObject) {
            if (Key == "name") {
                std::string const* Text = Value.tryAs<std::string>();
                if (Text == nullptr) {
                    return std::unexpected("cooktexture: deserializeAtlas: region 'name' must be string");
                }
                Region.Name = *Text;
                HasName = true;
            }
            else if (Key == "x" || Key == "y" || Key == "w" || Key == "h") {
                std::expected<uint64_t, std::string> Read = readAdtUint(Value, Key);
                if (!Read) {
                    return std::unexpected(std::move(Read.error()));
                }
                if (Key == "x") { Region.X = static_cast<uint32_t>(*Read); HasX = true; }
                else if (Key == "y") { Region.Y = static_cast<uint32_t>(*Read); HasY = true; }
                else if (Key == "w") { Region.Width = static_cast<uint32_t>(*Read); HasW = true; }
                else { Region.Height = static_cast<uint32_t>(*Read); HasH = true; }
            }
        }
        if (!HasName || !HasX || !HasY || !HasW || !HasH) {
            return std::unexpected("cooktexture: deserializeAtlas: region missing field");
        }
        if (static_cast<uint64_t>(Region.X) + Region.Width > Width
            || static_cast<uint64_t>(Region.Y) + Region.Height > Height) {
            return std::unexpected("cooktexture: deserializeAtlas: region out of bounds");
        }
        Out.Regions.push_back(std::move(Region));
    }
    return Out;
}

} // namespace infra::cooktexture

// CookTests.cpp — cooktexture / cookmesh 契约测试(自包含断言骨架).
//
// 覆盖: 双线性缩放已知值 / 尺寸规范化 / mip 链 / sRGB mip 常量保持 /
// 图集打包(不重叠/界内/像素拷贝/确定性/错误路径) / 焊接 / 法线 / 切线 /
// QEM 简化 / LOD 链 / 凸包 / 三类序列化往返与拒收。

#include <infra/asset/cookmesh/CookedMeshData.hpp>
#include <infra/asset/cookmesh/MeshCook.hpp>
#include <infra/asset/cooktexture/AtlasPacker.hpp>
#include <infra/asset/cooktexture/ImageCook.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "TestHarness.hpp"

using namespace infra::cooktexture;
using namespace infra::cookmesh;

namespace {

[[nodiscard]] ImageBuffer makeConstantImage(uint32_t Width, uint32_t Height, uint8_t Value)
{
    ImageBuffer Image;
    Image.Width = Width;
    Image.Height = Height;
    Image.Pixels.assign(static_cast<size_t>(Width) * Height * 4, Value);
    return Image;
}

using Point3 = std::array<float, 3>;

[[nodiscard]] Point3 pointOf(CookedMeshData const& Mesh, uint32_t Index)
{
    CookedVertex const& Vertex = Mesh.Vertices[Index];
    return Point3{Vertex.PositionX, Vertex.PositionY, Vertex.PositionZ};
}

[[nodiscard]] bool sameTriangle(Point3 const& A0, Point3 const& A1, Point3 const& A2,
                                Point3 const& B0, Point3 const& B1, Point3 const& B2)
{
    Point3 const A[3] = {A0, A1, A2};
    Point3 const B[3] = {B0, B1, B2};
    std::array<size_t, 3> Permutation{0, 1, 2};
    do {
        if (A[Permutation[0]] == B[0] && A[Permutation[1]] == B[1]
            && A[Permutation[2]] == B[2]) {
            return true;
        }
    } while (std::next_permutation(Permutation.begin(), Permutation.end()));
    return false;
}

/** @brief 平面四边形: (0,0,0)-(1,0,0)-(1,1,0)-(0,1,0), UV 对齐, 法线 +Z。 */
[[nodiscard]] CookedMeshData makeQuadMesh()
{
    CookedMeshData Mesh;
    Mesh.Vertices = {
        {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f},
        {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f},
        {1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f},
        {0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f},
    };
    Mesh.Indices = {0, 1, 2, 0, 2, 3};
    return Mesh;
}

/** @brief GridSize×GridSize 顶点的细分平面网格(z = 0, UV = 归一化坐标)。 */
[[nodiscard]] CookedMeshData makeGridMesh(uint32_t GridSize)
{
    CookedMeshData Mesh;
    Mesh.Vertices.reserve(static_cast<size_t>(GridSize) * GridSize);
    for (uint32_t Y = 0; Y < GridSize; ++Y) {
        for (uint32_t X = 0; X < GridSize; ++X) {
            Mesh.Vertices.push_back(CookedVertex{
                static_cast<float>(X), static_cast<float>(Y), 0.0f,
                0.0f, 0.0f, 1.0f,
                0.0f, 0.0f, 0.0f,
                static_cast<float>(X) / static_cast<float>(GridSize - 1),
                static_cast<float>(Y) / static_cast<float>(GridSize - 1)});
        }
    }
    Mesh.Indices.reserve(static_cast<size_t>(GridSize - 1) * (GridSize - 1) * 6);
    for (uint32_t Y = 0; Y + 1 < GridSize; ++Y) {
        for (uint32_t X = 0; X + 1 < GridSize; ++X) {
            uint32_t const Corner = Y * GridSize + X;
            Mesh.Indices.push_back(Corner);
            Mesh.Indices.push_back(Corner + 1);
            Mesh.Indices.push_back(Corner + GridSize);
            Mesh.Indices.push_back(Corner + 1);
            Mesh.Indices.push_back(Corner + GridSize + 1);
            Mesh.Indices.push_back(Corner + GridSize);
        }
    }
    return Mesh;
}

} // namespace

// ========================= cooktexture =========================

TEST_CASE(ResizeBilinearKnownValues)
{
    ImageBuffer Source{4, 4, std::vector<uint8_t>(64)};
    for (uint32_t Y = 0; Y < 4; ++Y) {
        for (uint32_t X = 0; X < 4; ++X) {
            uint8_t const Value = static_cast<uint8_t>(X + 4 * Y);
            for (uint32_t Channel = 0; Channel < 4; ++Channel) {
                Source.Pixels[(static_cast<size_t>(Y) * 4 + X) * 4 + Channel] = Value;
            }
        }
    }
    ImageBuffer const Out = resizeBilinear(Source, 2, 2);
    CHECK_EQ(Out.Width, 2u);
    CHECK_EQ(Out.Height, 2u);
    CHECK_EQ(Out.Pixels.size(), 16u);
    uint8_t const Expected[4] = {3, 5, 11, 13};
    for (size_t Pixel = 0; Pixel < 4; ++Pixel) {
        for (uint32_t Channel = 0; Channel < 4; ++Channel) {
            CHECK_EQ(Out.Pixels[Pixel * 4 + Channel], Expected[Pixel]);
        }
    }
    // 无效输入 → 空图像
    ImageBuffer const Invalid{2, 2, {1, 2, 3}};
    ImageBuffer const Empty = resizeBilinear(Invalid, 2, 2);
    CHECK_EQ(Empty.Width, 0u);
    CHECK(Empty.Pixels.empty());
}

TEST_CASE(NormalizeSizePolicies)
{
    ImageBuffer const Source = makeConstantImage(5, 5, 77);
    ImageBuffer const Floor = normalizeSize(Source, ESizePolicy::FloorPow2);
    CHECK_EQ(Floor.Width, 4u);
    CHECK_EQ(Floor.Height, 4u);
    CHECK_EQ(Floor.Pixels.size(), 64u);
    for (uint8_t const Value : Floor.Pixels) {
        CHECK_EQ(Value, static_cast<uint8_t>(77)); // 常量图缩放后仍为常量
    }
    ImageBuffer const Keep = normalizeSize(Source, ESizePolicy::Keep);
    CHECK_EQ(Keep.Width, 5u);
    CHECK_EQ(Keep.Height, 5u);

    // NearestPow2: 3 → 4(等距取上界), 5 → 4, 6 → 8(等距取上界), 7 → 8
    ImageBuffer const Nearest3 = normalizeSize(makeConstantImage(3, 3, 9), ESizePolicy::NearestPow2);
    CHECK_EQ(Nearest3.Width, 4u);
    CHECK_EQ(Nearest3.Height, 4u);
    ImageBuffer const Nearest5 = normalizeSize(makeConstantImage(5, 5, 9), ESizePolicy::NearestPow2);
    CHECK_EQ(Nearest5.Width, 4u);
    ImageBuffer const Nearest6 = normalizeSize(makeConstantImage(6, 6, 9), ESizePolicy::NearestPow2);
    CHECK_EQ(Nearest6.Width, 8u);
    ImageBuffer const Nearest7 = normalizeSize(makeConstantImage(7, 7, 9), ESizePolicy::NearestPow2);
    CHECK_EQ(Nearest7.Width, 8u);
    // 两轴独立判定: 5x6 → 4x8
    ImageBuffer const Mixed = normalizeSize(makeConstantImage(5, 6, 9), ESizePolicy::NearestPow2);
    CHECK_EQ(Mixed.Width, 4u);
    CHECK_EQ(Mixed.Height, 8u);

    // 已为 POT → 尺寸不变
    ImageBuffer const Pot = normalizeSize(makeConstantImage(8, 8, 3), ESizePolicy::FloorPow2);
    CHECK_EQ(Pot.Width, 8u);
    CHECK_EQ(Pot.Height, 8u);

    // 空输入 → 空输出
    ImageBuffer Invalid;
    ImageBuffer const Empty = normalizeSize(Invalid, ESizePolicy::FloorPow2);
    CHECK_EQ(Empty.Width, 0u);
    CHECK(Empty.Pixels.empty());
}

TEST_CASE(MipChainLevelsAndSizes)
{
    ImageBuffer const Source = makeConstantImage(8, 8, 100);
    std::vector<ImageBuffer> const Chain = computeMipChain(Source, 0);
    CHECK_EQ(Chain.size(), 4u);
    CHECK_EQ(Chain[0].Width, 8u);
    CHECK_EQ(Chain[0].Height, 8u);
    CHECK_EQ(Chain[1].Width, 4u);
    CHECK_EQ(Chain[1].Height, 4u);
    CHECK_EQ(Chain[2].Width, 2u);
    CHECK_EQ(Chain[2].Height, 2u);
    CHECK_EQ(Chain[3].Width, 1u);
    CHECK_EQ(Chain[3].Height, 1u);

    std::vector<ImageBuffer> const Limited = computeMipChain(Source, 2);
    CHECK_EQ(Limited.size(), 2u);
    CHECK_EQ(Limited[0].Width, 8u);
    CHECK_EQ(Limited[1].Width, 4u);

    std::vector<ImageBuffer> const Single = computeMipChain(makeConstantImage(1, 1, 7), 0);
    CHECK_EQ(Single.size(), 1u);
}

TEST_CASE(MipChainConstantPreserved)
{
    ImageBuffer const Source = makeConstantImage(8, 8, 100);
    std::vector<ImageBuffer> const Chain = computeMipChain(Source, 0);
    for (ImageBuffer const& Level : Chain) {
        for (uint8_t const Value : Level.Pixels) {
            CHECK_EQ(Value, static_cast<uint8_t>(100));
        }
    }
}

TEST_CASE(SrgbMipConstantPreserved)
{
    ImageBuffer const Source = makeConstantImage(8, 8, 128);
    std::vector<ImageBuffer> const Chain = computeMipChainSrgb(Source, 0);
    CHECK_EQ(Chain.size(), 4u);
    for (ImageBuffer const& Level : Chain) {
        for (size_t Index = 0; Index < Level.Pixels.size(); Index += 4) {
            for (uint32_t Channel = 0; Channel < 3; ++Channel) {
                int32_t const Delta = std::abs(
                    static_cast<int32_t>(Level.Pixels[Index + Channel]) - 128);
                CHECK(Delta <= 2);
            }
        }
    }
}

// ========================= 图集 =========================

TEST_CASE(AtlasPackTenRects)
{
    uint32_t const Sizes[10][2] = {
        {5, 7}, {8, 3}, {4, 4}, {9, 2}, {3, 9}, {6, 6}, {7, 5}, {2, 8}, {10, 4}, {4, 10}};
    std::vector<std::pair<std::string, ImageBuffer>> Images;
    std::array<uint8_t, 10> Red{}, Green{}, Blue{};
    for (uint32_t Index = 0; Index < 10; ++Index) {
        Red[Index] = static_cast<uint8_t>((Index * 29 + 7) % 256);
        Green[Index] = static_cast<uint8_t>((Index * 53 + 13) % 256);
        Blue[Index] = static_cast<uint8_t>((Index * 71 + 19) % 256);
        ImageBuffer Image;
        Image.Width = Sizes[Index][0];
        Image.Height = Sizes[Index][1];
        Image.Pixels.resize(static_cast<size_t>(Image.Width) * Image.Height * 4);
        for (size_t Pixel = 0; Pixel < Image.Pixels.size(); Pixel += 4) {
            Image.Pixels[Pixel + 0] = Red[Index];
            Image.Pixels[Pixel + 1] = Green[Index];
            Image.Pixels[Pixel + 2] = Blue[Index];
            Image.Pixels[Pixel + 3] = 255;
        }
        Images.emplace_back("img" + std::to_string(Index), std::move(Image));
    }
    AtlasPackOptions const Options{2, 64, 64, true};
    std::expected<AtlasImage, std::string> const Result = packAtlas(Images, Options);
    REQUIRE(Result.has_value());
    AtlasImage const& Atlas = *Result;
    CHECK_EQ(Atlas.Regions.size(), 10u);
    CHECK_EQ(Atlas.Rgba.size(), static_cast<size_t>(Atlas.Width) * Atlas.Height * 4);

    auto FindRegion = [&Atlas](std::string_view Name) -> AtlasRegion const* {
        for (AtlasRegion const& Region : Atlas.Regions) {
            if (Region.Name == Name) {
                return &Region;
            }
        }
        return nullptr;
    };
    for (uint32_t Index = 0; Index < 10; ++Index) {
        std::string const Name = "img" + std::to_string(Index);
        AtlasRegion const* Region = FindRegion(Name);
        REQUIRE(Region != nullptr);
        CHECK_EQ(Region->Width, Sizes[Index][0]);
        CHECK_EQ(Region->Height, Sizes[Index][1]);
        CHECK(Region->X + Region->Width <= Atlas.Width);
        CHECK(Region->Y + Region->Height <= Atlas.Height);
        // 角点像素必须来自对应源图
        auto PixelAt = [&Atlas](uint32_t X, uint32_t Y, uint32_t Channel) {
            return Atlas.Rgba[(static_cast<size_t>(Y) * Atlas.Width + X) * 4 + Channel];
        };
        CHECK_EQ(PixelAt(Region->X, Region->Y, 0), Red[Index]);
        CHECK_EQ(PixelAt(Region->X + Region->Width - 1, Region->Y + Region->Height - 1, 2),
                 Blue[Index]);
    }
    // 两两不重叠(含 Padding 边框, 边缘相接允许)
    uint32_t const P = Options.Padding;
    for (size_t A = 0; A < Atlas.Regions.size(); ++A) {
        for (size_t B = A + 1; B < Atlas.Regions.size(); ++B) {
            AtlasRegion const& RA = Atlas.Regions[A];
            AtlasRegion const& RB = Atlas.Regions[B];
            bool const Separated =
                RA.X + RA.Width + 2 * P <= RB.X || RB.X + RB.Width + 2 * P <= RA.X
                || RA.Y + RA.Height + 2 * P <= RB.Y || RB.Y + RB.Height + 2 * P <= RA.Y;
            CHECK(Separated);
        }
    }
    // 确定性: 两次打包逐字节一致
    std::expected<AtlasImage, std::string> const Result2 = packAtlas(Images, Options);
    REQUIRE(Result2.has_value());
    CHECK_EQ(Atlas.Width, Result2->Width);
    CHECK_EQ(Atlas.Height, Result2->Height);
    CHECK(Atlas.Rgba == Result2->Rgba);
    for (size_t Index = 0; Index < Atlas.Regions.size(); ++Index) {
        CHECK_EQ(Atlas.Regions[Index].Name, Result2->Regions[Index].Name);
        CHECK_EQ(Atlas.Regions[Index].X, Result2->Regions[Index].X);
        CHECK_EQ(Atlas.Regions[Index].Y, Result2->Regions[Index].Y);
        CHECK_EQ(Atlas.Regions[Index].Width, Result2->Regions[Index].Width);
        CHECK_EQ(Atlas.Regions[Index].Height, Result2->Regions[Index].Height);
    }
}

TEST_CASE(AtlasPackErrors)
{
    ImageBuffer const Small = makeConstantImage(4, 4, 1);
    std::vector<std::pair<std::string, ImageBuffer>> const Duplicated{
        {"same", Small}, {"same", Small}};
    CHECK(!packAtlas(Duplicated, AtlasPackOptions{}).has_value());

    // 单图超出上限(槽位高 10+4 > MaxHeight 8)
    ImageBuffer const Big = makeConstantImage(10, 10, 1);
    CHECK(!packAtlas({{"big", Big}}, AtlasPackOptions{2, 4096, 8, true}).has_value());

    // 非法选项
    CHECK(!packAtlas({{"a", Small}}, AtlasPackOptions{0, 0, 0, true}).has_value());
}

// ========================= cookmesh =========================

TEST_CASE(WeldReducesVertices)
{
    CookedMeshData Mesh = makeQuadMesh();
    uint32_t const OriginalVertices = static_cast<uint32_t>(Mesh.Vertices.size());
    // 追加一份完全重复的四边形
    for (uint32_t Index = 0; Index < OriginalVertices; ++Index) {
        Mesh.Vertices.push_back(Mesh.Vertices[Index]);
    }
    Mesh.Indices.insert(Mesh.Indices.end(), {4, 5, 6, 4, 6, 7});

    CookedMeshData const Welded = doWeld(Mesh, 1e-4f);
    CHECK_EQ(Welded.Vertices.size(), OriginalVertices);
    CHECK_EQ(Welded.Indices.size(), 12u);
    for (uint32_t const Index : Welded.Indices) {
        CHECK(Index < Welded.Vertices.size());
    }
    // 每个输出三角形的角点位置必须与原四边形三角形一致
    Point3 const T0A = pointOf(Mesh, 0);
    Point3 const T0B = pointOf(Mesh, 1);
    Point3 const T0C = pointOf(Mesh, 2);
    Point3 const T1A = pointOf(Mesh, 0);
    Point3 const T1B = pointOf(Mesh, 2);
    Point3 const T1C = pointOf(Mesh, 3);
    size_t const FaceCount = Welded.Indices.size() / 3;
    for (size_t Face = 0; Face < FaceCount; ++Face) {
        Point3 const A = pointOf(Welded, Welded.Indices[Face * 3 + 0]);
        Point3 const B = pointOf(Welded, Welded.Indices[Face * 3 + 1]);
        Point3 const C = pointOf(Welded, Welded.Indices[Face * 3 + 2]);
        CHECK(sameTriangle(A, B, C, T0A, T0B, T0C) || sameTriangle(A, B, C, T1A, T1B, T1C));
    }
}

TEST_CASE(GenerateNormalsFlatPlane)
{
    CookedMeshData Mesh = makeQuadMesh();
    // 输入法线置零, 验证输出
    for (CookedVertex& Vertex : Mesh.Vertices) {
        Vertex.NormalX = Vertex.NormalY = Vertex.NormalZ = 0.0f;
    }
    for (bool const AngleWeighted : {false, true}) {
        CookedMeshData const WithNormals = doGenerateNormals(Mesh, AngleWeighted);
        for (CookedVertex const& Vertex : WithNormals.Vertices) {
            CHECK(std::abs(Vertex.NormalX) < 1e-6f);
            CHECK(std::abs(Vertex.NormalY) < 1e-6f);
            CHECK(std::abs(Vertex.NormalZ - 1.0f) < 1e-6f);
            float const Length = std::sqrt(Vertex.NormalX * Vertex.NormalX
                                           + Vertex.NormalY * Vertex.NormalY
                                           + Vertex.NormalZ * Vertex.NormalZ);
            CHECK(std::abs(Length - 1.0f) < 1e-5f);
        }
        // 位置/UV 不变
        for (size_t Index = 0; Index < Mesh.Vertices.size(); ++Index) {
            CHECK_EQ(WithNormals.Vertices[Index].PositionX, Mesh.Vertices[Index].PositionX);
            CHECK_EQ(WithNormals.Vertices[Index].U, Mesh.Vertices[Index].U);
        }
    }
}

TEST_CASE(GenerateTangentsUvAligned)
{
    CookedMeshData const Mesh = makeQuadMesh();
    CookedMeshData const WithTangents = doGenerateTangents(Mesh);
    for (CookedVertex const& Vertex : WithTangents.Vertices) {
        CHECK(std::abs(Vertex.TangentX - 1.0f) < 1e-5f);
        CHECK(std::abs(Vertex.TangentY) < 1e-5f);
        CHECK(std::abs(Vertex.TangentZ) < 1e-5f);
        float const Dot = Vertex.TangentX * Vertex.NormalX + Vertex.TangentY * Vertex.NormalY
                        + Vertex.TangentZ * Vertex.NormalZ;
        CHECK(std::abs(Dot) < 1e-5f);
    }
}

TEST_CASE(SimplifyGridRatioAndBounds)
{
    CookedMeshData const Original = makeGridMesh(8);
    CHECK_EQ(Original.Indices.size(), 98u * 3);
    infra::AABB const OriginalBounds = Original.computeBounds();

    CookedMeshData const Simplified = doSimplify(Original, 0.5f);
    CHECK_EQ(Simplified.Indices.size() % 3, 0u);
    CHECK(Simplified.Indices.size() / 3 <= 98u / 2);
    for (uint32_t const Index : Simplified.Indices) {
        CHECK(Index < Simplified.Vertices.size());
    }
    for (CookedVertex const& Vertex : Simplified.Vertices) {
        CHECK(std::isfinite(Vertex.PositionX));
        CHECK(std::isfinite(Vertex.PositionY));
        CHECK(std::isfinite(Vertex.PositionZ));
    }
    // 无重复索引三角形
    for (size_t Face = 0; Face < Simplified.Indices.size() / 3; ++Face) {
        uint32_t const A = Simplified.Indices[Face * 3 + 0];
        uint32_t const B = Simplified.Indices[Face * 3 + 1];
        uint32_t const C = Simplified.Indices[Face * 3 + 2];
        CHECK(A != B);
        CHECK(B != C);
        CHECK(A != C);
    }
    // 包围盒保持在原包围盒 ±1e-3 内
    infra::AABB const NewBounds = Simplified.computeBounds();
    CHECK(NewBounds.Min.x() >= OriginalBounds.Min.x() - 1e-3f);
    CHECK(NewBounds.Min.y() >= OriginalBounds.Min.y() - 1e-3f);
    CHECK(NewBounds.Min.z() >= OriginalBounds.Min.z() - 1e-3f);
    CHECK(NewBounds.Max.x() <= OriginalBounds.Max.x() + 1e-3f);
    CHECK(NewBounds.Max.y() <= OriginalBounds.Max.y() + 1e-3f);
    CHECK(NewBounds.Max.z() <= OriginalBounds.Max.z() + 1e-3f);

    // 比例 1.0 → 原样返回
    CookedMeshData const Unchanged = doSimplify(Original, 1.0f);
    CHECK_EQ(Unchanged.Indices.size(), Original.Indices.size());
    CHECK_EQ(Unchanged.Vertices.size(), Original.Vertices.size());
}

TEST_CASE(LodChainCountsNonIncreasing)
{
    CookedMeshData const Grid = makeGridMesh(8);
    float const Ratios[3] = {1.0f, 0.5f, 0.25f};
    std::vector<CookedMeshData> const Chain = buildLodChain(Grid, Ratios);
    CHECK_EQ(Chain.size(), 3u);
    CHECK_EQ(Chain[0].Indices.size(), Grid.Indices.size());
    CHECK(Chain[1].Indices.size() <= Chain[0].Indices.size());
    CHECK(Chain[2].Indices.size() <= Chain[1].Indices.size());
    // 目标三角形数 = llround(98 * 0.25) = 25(半数远离零舍入)
    CHECK(Chain[2].Indices.size() / 3
          <= static_cast<size_t>(std::llround(98.0 * 0.25)));

    // 非法比例(非递减 / 越界)→ 空链
    float const Increasing[2] = {0.5f, 0.8f};
    CHECK(buildLodChain(Grid, Increasing).empty());
    float const OutOfRange[1] = {1.2f};
    CHECK(buildLodChain(Grid, OutOfRange).empty());
}

TEST_CASE(ConvexHullCube)
{
    std::vector<std::array<float, 3>> Points;
    for (uint32_t Corner = 0; Corner < 8; ++Corner) {
        Points.push_back({(Corner & 1) ? 1.0f : -1.0f,
                          (Corner & 2) ? 1.0f : -1.0f,
                          (Corner & 4) ? 1.0f : -1.0f});
    }
    Points.push_back({0.0f, 0.0f, 0.0f});          // 内部点
    Points.push_back({0.2f, 0.1f, -0.3f});         // 内部点
    Points.push_back({0.9f, 0.9f, 0.9f});          // 近角点(保留, 非重复)

    std::expected<CookedMeshData, std::string> const Hull = computeConvexHull(Points);
    REQUIRE(Hull.has_value());
    CHECK_EQ(Hull->Indices.size() % 3, 0u);
    CHECK(Hull->Indices.size() >= 12u * 3);
    for (uint32_t const Index : Hull->Indices) {
        CHECK(Index < Hull->Vertices.size());
    }

    std::array<float, 3> Centroid{0.0f, 0.0f, 0.0f};
    for (auto const& Point : Points) {
        Centroid[0] += Point[0];
        Centroid[1] += Point[1];
        Centroid[2] += Point[2];
    }
    Centroid[0] /= static_cast<float>(Points.size());
    Centroid[1] /= static_cast<float>(Points.size());
    Centroid[2] /= static_cast<float>(Points.size());

    size_t const FaceCount = Hull->Indices.size() / 3;
    for (size_t Face = 0; Face < FaceCount; ++Face) {
        Point3 const A = pointOf(*Hull, Hull->Indices[Face * 3 + 0]);
        Point3 const B = pointOf(*Hull, Hull->Indices[Face * 3 + 1]);
        Point3 const C = pointOf(*Hull, Hull->Indices[Face * 3 + 2]);
        Point3 const Normal{
            (B[1] - A[1]) * (C[2] - A[2]) - (B[2] - A[2]) * (C[1] - A[1]),
            (B[2] - A[2]) * (C[0] - A[0]) - (B[0] - A[0]) * (C[2] - A[2]),
            (B[0] - A[0]) * (C[1] - A[1]) - (B[1] - A[1]) * (C[0] - A[0])};
        float const LengthSquared = Normal[0] * Normal[0] + Normal[1] * Normal[1]
                                  + Normal[2] * Normal[2];
        CHECK(LengthSquared > 0.0f);
        // 外法向: 质心在负侧
        float const Outward = Normal[0] * (A[0] - Centroid[0])
                            + Normal[1] * (A[1] - Centroid[1])
                            + Normal[2] * (A[2] - Centroid[2]);
        CHECK(Outward > 0.0f);
        // 所有输入点在面内/面上
        for (auto const& Point : Points) {
            float const Distance = Normal[0] * (Point[0] - A[0])
                                 + Normal[1] * (Point[1] - A[1])
                                 + Normal[2] * (Point[2] - A[2]);
            CHECK(Distance <= 1e-3f);
        }
    }

    // 退化输入 → 错误
    std::vector<std::array<float, 3>> const Flat{
        {0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 1.0f, 0.0f}};
    CHECK(!computeConvexHull(Flat).has_value());
    std::vector<std::array<float, 3>> const Few{{0.0f, 0.0f, 0.0f}};
    CHECK(!computeConvexHull(Few).has_value());
}

// ========================= 序列化往返 =========================

TEST_CASE(SerializationRoundtrips)
{
    // --- ImageBuffer ---
    ImageBuffer Image{3, 2, std::vector<uint8_t>(24)};
    for (size_t Index = 0; Index < Image.Pixels.size(); ++Index) {
        Image.Pixels[Index] = static_cast<uint8_t>(Index * 7 + 1);
    }
    std::expected<std::vector<std::byte>, std::string> const ImageBytes = serializeImage(Image);
    REQUIRE(ImageBytes.has_value());
    std::expected<ImageBuffer, std::string> const ImageBack =
        deserializeImage(std::span<std::byte const>{*ImageBytes});
    REQUIRE(ImageBack.has_value());
    CHECK_EQ(ImageBack->Width, 3u);
    CHECK_EQ(ImageBack->Height, 2u);
    CHECK(ImageBack->Pixels == Image.Pixels);

    // 截断拒绝 / 空输入拒绝 / 尺寸不匹配拒绝
    std::span<std::byte const> const Truncated{
        ImageBytes->data(), ImageBytes->size() - 1};
    CHECK(!deserializeImage(Truncated).has_value());
    CHECK(!deserializeImage({}).has_value());
    ImageBuffer const BadImage{2, 2, {1, 2, 3}};
    CHECK(!serializeImage(BadImage).has_value());

    // --- AtlasImage ---
    std::vector<std::pair<std::string, ImageBuffer>> Images;
    Images.emplace_back("a", makeConstantImage(3, 5, 10));
    Images.emplace_back("b", makeConstantImage(6, 2, 20));
    Images.emplace_back("c", makeConstantImage(4, 4, 30));
    std::expected<AtlasImage, std::string> const Packed = packAtlas(Images, {});
    REQUIRE(Packed.has_value());
    std::expected<std::vector<std::byte>, std::string> const AtlasBytes = serializeAtlas(*Packed);
    REQUIRE(AtlasBytes.has_value());
    std::expected<AtlasImage, std::string> const AtlasBack =
        deserializeAtlas(std::span<std::byte const>{*AtlasBytes});
    REQUIRE(AtlasBack.has_value());
    CHECK_EQ(AtlasBack->Width, Packed->Width);
    CHECK_EQ(AtlasBack->Height, Packed->Height);
    CHECK(AtlasBack->Rgba == Packed->Rgba);
    REQUIRE(AtlasBack->Regions.size() == Packed->Regions.size());
    for (size_t Index = 0; Index < Packed->Regions.size(); ++Index) {
        CHECK_EQ(AtlasBack->Regions[Index].Name, Packed->Regions[Index].Name);
        CHECK_EQ(AtlasBack->Regions[Index].X, Packed->Regions[Index].X);
        CHECK_EQ(AtlasBack->Regions[Index].Y, Packed->Regions[Index].Y);
        CHECK_EQ(AtlasBack->Regions[Index].Width, Packed->Regions[Index].Width);
        CHECK_EQ(AtlasBack->Regions[Index].Height, Packed->Regions[Index].Height);
    }
    CHECK(!deserializeAtlas({}).has_value());

    // --- CookedMeshData ---
    CookedMeshData Mesh = makeQuadMesh();
    Mesh.Vertices[0].TangentX = 0.5f;
    std::expected<std::vector<std::byte>, std::string> const MeshBytes = Mesh.serialize();
    REQUIRE(MeshBytes.has_value());
    std::expected<CookedMeshData, std::string> const MeshBack =
        CookedMeshData::deserialize(std::span<std::byte const>{*MeshBytes});
    REQUIRE(MeshBack.has_value());
    REQUIRE(MeshBack->Vertices.size() == Mesh.Vertices.size());
    for (size_t Index = 0; Index < Mesh.Vertices.size(); ++Index) {
        CHECK_EQ(MeshBack->Vertices[Index].PositionX, Mesh.Vertices[Index].PositionX);
        CHECK_EQ(MeshBack->Vertices[Index].PositionY, Mesh.Vertices[Index].PositionY);
        CHECK_EQ(MeshBack->Vertices[Index].PositionZ, Mesh.Vertices[Index].PositionZ);
        CHECK_EQ(MeshBack->Vertices[Index].NormalX, Mesh.Vertices[Index].NormalX);
        CHECK_EQ(MeshBack->Vertices[Index].NormalY, Mesh.Vertices[Index].NormalY);
        CHECK_EQ(MeshBack->Vertices[Index].NormalZ, Mesh.Vertices[Index].NormalZ);
        CHECK_EQ(MeshBack->Vertices[Index].TangentX, Mesh.Vertices[Index].TangentX);
        CHECK_EQ(MeshBack->Vertices[Index].TangentY, Mesh.Vertices[Index].TangentY);
        CHECK_EQ(MeshBack->Vertices[Index].TangentZ, Mesh.Vertices[Index].TangentZ);
        CHECK_EQ(MeshBack->Vertices[Index].U, Mesh.Vertices[Index].U);
        CHECK_EQ(MeshBack->Vertices[Index].V, Mesh.Vertices[Index].V);
    }
    CHECK(MeshBack->Indices == Mesh.Indices);
    std::span<std::byte const> const MeshTruncated{
        MeshBytes->data(), MeshBytes->size() - 1};
    CHECK(!CookedMeshData::deserialize(MeshTruncated).has_value());
    CHECK(!CookedMeshData::deserialize({}).has_value());

    // MeshData 互转(切线置零/丢弃)
    infra::asset::MeshData const RoundTrip = Mesh.toMeshData();
    CookedMeshData const BackAgain = CookedMeshData::fromMeshData(RoundTrip);
    REQUIRE(BackAgain.Vertices.size() == Mesh.Vertices.size());
    CHECK_EQ(BackAgain.Vertices[0].TangentX, 0.0f);
    CHECK_EQ(BackAgain.Vertices[1].PositionY, Mesh.Vertices[1].PositionY);
}

// ============================================================================
// ObjTranslator.cpp — Wavefront OBJ 文本翻译器实现
// ============================================================================
//
// 语法子集与法线策略见 ObjTranslator.hpp。实现要点:
//   * 手动行扫描(不依赖 locale): 每行一个 string_view, 空白为 ' '/'\t'/'\r';
//   * 数值解析用 std::from_chars(无 locale 依赖、快速、失败显式);
//   * 顶点去重键 = (位置索引, 纹理索引, 法线索引) 打包 u64, 按对象隔离;
//   * 每 1024 行检查 stop_token; 诊断上限 100 条后截断。

#include <infra/asset/translators/ObjTranslator.hpp>

#include <infra/asset/mesh/MeshData.hpp>
#include <infra/asset/scene/SceneData.hpp>
#include <infra/math/Hash.hpp>

#include <charconv>
#include <cmath>
#include <string>
#include <unordered_map>
#include <utility>

namespace infra::asset {

namespace {

inline constexpr size_t MaxDiagnostics = 100;
inline constexpr size_t MaxLineBytes = 65536;
inline constexpr size_t StopCheckInterval = 1024;

struct Float3 {
    float X{}, Y{}, Z{};
};

struct FaceRef {
    uint32_t Position{};    // 1-based 解析后索引; 0 = 未给出/无效
    uint32_t TexCoord{};    // 1-based; 0 = 未给出
    uint32_t Normal{};      // 1-based; 0 = 未给出
};

/** @brief 顶点去重键: (位置, 纹理, 法线) 三元组; 0 = 分量未给出。 */
struct VertexKey {
    uint32_t Position{0};
    uint32_t TexCoord{0};
    uint32_t Normal{0};
    [[nodiscard]] bool operator==(VertexKey const&) const noexcept = default;
};

struct VertexKeyHash {
    [[nodiscard]] size_t operator()(VertexKey const& Key) const noexcept
    {
        uint64_t Value = static_cast<uint64_t>(Key.Position)
                       | (static_cast<uint64_t>(Key.TexCoord) << 32);
        Value ^= static_cast<uint64_t>(Key.Normal) * 0x9E37'79B9'7F4A'7C15ull;
        return infra::hash::mixHash(static_cast<size_t>(Value));
    }
};

/** @brief 单对象累积器(顶点/索引按对象去重)。 */
struct ObjectBuilder {
    std::string Name;
    std::vector<MeshVertex> Vertices;
    std::vector<uint32_t> Indices;
    std::unordered_map<VertexKey, uint32_t, VertexKeyHash> VertexMap;
    infra::AABB Bounds{};
    bool HasVertices{false};
};

struct ParseState {
    TranslateContext const& Context;
    std::vector<Float3> Positions;
    std::vector<Float3> Normals;
    std::vector<Float3> TexCoords;
    std::vector<ObjectBuilder> Objects;
    ObjectBuilder* Current{nullptr};
    size_t LineNumber{0};
    size_t LineCount{0};
    std::string LastMaterial;
    bool HasMaterials{false};   // 是否出现过 usemtl(v2: 材质分组优先于 o/g)
    bool AnyDiagnosticOverflow{false};
};

/** @brief 追加诊断(上限后截断, 截断只提示一次)。 */
void addDiagnostic(ParseState& State, std::string Message)
{
    if (State.Context.Diagnostics.size() >= MaxDiagnostics) {
        if (!State.AnyDiagnosticOverflow) {
            State.AnyDiagnosticOverflow = true;
            State.Context.Diagnostics.push_back("obj: 诊断过多, 后续告警已截断");
        }
        return;
    }
    State.Context.Diagnostics.push_back(
        "obj: 行 " + std::to_string(State.LineNumber) + ": " + std::move(Message));
}

[[nodiscard]] bool isSpace(char C) noexcept
{
    return C == ' ' || C == '\t' || C == '\r';
}

[[nodiscard]] bool parseFloatToken(std::string_view Token, float& Out) noexcept
{
    char const* Begin = Token.data();
    char const* End = Begin + Token.size();
    auto Result = std::from_chars(Begin, End, Out);
    return Result.ec == std::errc{} && Result.ptr == End;
}

/** @brief 解析 "1" / "1/2" / "1//3" / "1/2/3" 形式的角点引用(1-based 或负相对)。 */
[[nodiscard]] bool parseFaceRef(std::string_view Token, FaceRef& Out,
                                ParseState const& State, std::string& Error)
{
    size_t FirstSlash = Token.find('/');
    size_t SecondSlash = FirstSlash == std::string_view::npos
                             ? std::string_view::npos
                             : Token.find('/', FirstSlash + 1);

    auto ParseComponent = [&](std::string_view Part, uint32_t Count, uint32_t& Target) -> bool {
        if (Part.empty()) {
            return true;   // 空分量 = 未给出
        }
        int64_t Raw = 0;
        auto Result = std::from_chars(Part.data(), Part.data() + Part.size(), Raw);
        if (Result.ec != std::errc{} || Result.ptr != Part.data() + Part.size()) {
            Error = "面角点索引不是整数: " + std::string(Part);
            return false;
        }
        int64_t Resolved = Raw < 0 ? static_cast<int64_t>(Count) + Raw + 1 : Raw;
        if (Resolved < 1 || static_cast<uint64_t>(Resolved) > Count) {
            Error = "面角点索引越界: " + std::string(Part)
                  + "(当前总数 " + std::to_string(Count) + ")";
            return false;
        }
        Target = static_cast<uint32_t>(Resolved);
        return true;
    };

    std::string_view PositionPart;
    std::string_view TexCoordPart;
    std::string_view NormalPart;
    if (FirstSlash == std::string_view::npos) {
        PositionPart = Token;   // "i"
    } else if (SecondSlash == std::string_view::npos) {
        PositionPart = Token.substr(0, FirstSlash);
        TexCoordPart = Token.substr(FirstSlash + 1);   // "i/t"
    } else if (SecondSlash == FirstSlash + 1) {
        PositionPart = Token.substr(0, FirstSlash);
        NormalPart = Token.substr(SecondSlash + 1);    // "i//n"
    } else {
        PositionPart = Token.substr(0, FirstSlash);
        TexCoordPart = Token.substr(FirstSlash + 1, SecondSlash - FirstSlash - 1);
        NormalPart = Token.substr(SecondSlash + 1);    // "i/t/n"
    }

    if (!ParseComponent(PositionPart, static_cast<uint32_t>(State.Positions.size()),
                        Out.Position)) {
        return false;
    }
    if (!ParseComponent(TexCoordPart, static_cast<uint32_t>(State.TexCoords.size()),
                        Out.TexCoord)) {
        return false;
    }
    if (!ParseComponent(NormalPart, static_cast<uint32_t>(State.Normals.size()),
                        Out.Normal)) {
        return false;
    }
    if (Out.Position == 0) {
        Error = "面角点缺少位置索引";
        return false;
    }
    return true;
}

/** @brief 取/切当前对象(按名复用; 超过对象上限返回 false)。 */
[[nodiscard]] bool selectObject(ParseState& State, std::string Name, std::string& Error)
{
    for (ObjectBuilder& Object : State.Objects) {
        if (Object.Name == Name) {
            State.Current = &Object;
            return true;
        }
    }
    if (State.Objects.size() >= State.Context.Limits.MaxSceneObjects) {
        Error = "对象数超过上限 " + std::to_string(State.Context.Limits.MaxSceneObjects);
        return false;
    }
    State.Objects.push_back(ObjectBuilder{});
    State.Objects.back().Name = std::move(Name);
    State.Current = &State.Objects.back();
    return true;
}

/** @brief 三角形平面法线; 退化返回 false(Out 未定义)。 */
[[nodiscard]] bool triangleNormal(Float3 const& A, Float3 const& B, Float3 const& C,
                                  infra::Vec3f& Out)
{
    infra::Vec3f const AB{B.X - A.X, B.Y - A.Y, B.Z - A.Z};
    infra::Vec3f const AC{C.X - A.X, C.Y - A.Y, C.Z - A.Z};
    infra::Vec3f const Cross = infra::Vec3f::cross(AB, AC);
    float const LengthSquared = Cross.lengthSquared();
    if (!(LengthSquared > 1e-24f)) {
        return false;
    }
    Out = Cross / std::sqrt(LengthSquared);
    return true;
}

/** @brief 向当前对象追加一个三角形角点(去重或新建); 超限返回 false。 */
[[nodiscard]] bool emitVertex(ParseState& State, uint32_t PositionIndex,
                              uint32_t TexCoordIndex, uint32_t NormalIndex,
                              infra::Vec3f const& FlatNormal, std::string& Error)
{
    ObjectBuilder& Object = *State.Current;
    if (Object.Vertices.size() >= State.Context.Limits.MaxMeshVertices) {
        Error = "顶点数超过上限 " + std::to_string(State.Context.Limits.MaxMeshVertices);
        return false;
    }

    VertexKey const Key{PositionIndex - 1, TexCoordIndex - 1, NormalIndex - 1};
    auto It = Object.VertexMap.find(Key);
    if (It != Object.VertexMap.end()) {
        Object.Indices.push_back(It->second);
        return true;
    }

    Float3 const& Position = State.Positions[PositionIndex - 1];
    MeshVertex Vertex;
    Vertex.PositionX = Position.X;
    Vertex.PositionY = Position.Y;
    Vertex.PositionZ = Position.Z;
    if (NormalIndex != 0) {
        Float3 const& Normal = State.Normals[NormalIndex - 1];
        Vertex.NormalX = Normal.X;
        Vertex.NormalY = Normal.Y;
        Vertex.NormalZ = Normal.Z;
    } else {
        Vertex.NormalX = FlatNormal.x();
        Vertex.NormalY = FlatNormal.y();
        Vertex.NormalZ = FlatNormal.z();
    }
    if (TexCoordIndex != 0) {
        Float3 const& TexCoord = State.TexCoords[TexCoordIndex - 1];
        Vertex.U = TexCoord.X;
        Vertex.V = TexCoord.Y;
    }

    uint32_t const NewIndex = static_cast<uint32_t>(Object.Vertices.size());
    Object.Vertices.push_back(Vertex);
    Object.Indices.push_back(NewIndex);
    Object.VertexMap.emplace(Key, NewIndex);

    infra::Vec3f const Point{Vertex.PositionX, Vertex.PositionY, Vertex.PositionZ};
    if (!Object.HasVertices) {
        Object.Bounds = infra::AABB(Point, Point);
        Object.HasVertices = true;
    } else {
        Object.Bounds = Object.Bounds.expanded(Point);
    }
    return true;
}

/** @brief 处理一个面(扇三角化); 坏角点/退化三角形跳过并记诊断。 */
void parseFace(ParseState& State, std::span<std::string_view const> Tokens)
{
    size_t const CornerCount = Tokens.size() - 1;
    if (CornerCount < 3) {
        addDiagnostic(State, "面少于 3 个角点, 已跳过");
        return;
    }
    if (CornerCount > State.Context.Limits.MaxFaceVertices) {
        addDiagnostic(State, "面角点数 " + std::to_string(CornerCount) + " 超过上限 "
                            + std::to_string(State.Context.Limits.MaxFaceVertices) + ", 已跳过");
        return;
    }

    std::vector<FaceRef> Corners(CornerCount);
    for (size_t Index = 0; Index < CornerCount; ++Index) {
        std::string Error;
        if (!parseFaceRef(Tokens[Index + 1], Corners[Index], State, Error)) {
            addDiagnostic(State, Error + "(该面已跳过)");
            return;
        }
    }

    // 扇三角化: (0, i, i+1)
    for (size_t Index = 1; Index + 1 < CornerCount; ++Index) {
        FaceRef const& A = Corners[0];
        FaceRef const& B = Corners[Index];
        FaceRef const& C = Corners[Index + 1];

        infra::Vec3f FlatNormal{};
        if (A.Normal == 0 || B.Normal == 0 || C.Normal == 0) {
            if (!triangleNormal(State.Positions[A.Position - 1],
                                State.Positions[B.Position - 1],
                                State.Positions[C.Position - 1], FlatNormal)) {
                addDiagnostic(State, "退化三角形(零面积), 已跳过");
                continue;
            }
        }

        std::string Error;
        if (!emitVertex(State, A.Position, A.TexCoord, A.Normal, FlatNormal, Error)
            || !emitVertex(State, B.Position, B.TexCoord, B.Normal, FlatNormal, Error)
            || !emitVertex(State, C.Position, C.TexCoord, C.Normal, FlatNormal, Error)) {
            addDiagnostic(State, std::move(Error));
            return;   // 限额触发: 停止本面(整体导入仍继续, 但计数已到顶)
        }
    }
}

/** @brief 追加纹理坐标(vt: 2D 为主, 兼容第 3 分量 w); 超限返回 false。 */
[[nodiscard]] bool appendTexCoord(ParseState& State,
                                  std::span<std::string_view const> Tokens,
                                  size_t LimitCount)
{
    if (State.TexCoords.size() >= LimitCount) {
        addDiagnostic(State, "纹理坐标 数量超过上限 " + std::to_string(LimitCount));
        return false;
    }
    if (Tokens.size() < 3) {
        addDiagnostic(State, "纹理坐标 缺少数值");
        return false;
    }
    Float3 Value{};
    if (!parseFloatToken(Tokens[1], Value.X) || !parseFloatToken(Tokens[2], Value.Y)) {
        addDiagnostic(State, "纹理坐标 数值解析失败");
        return false;
    }
    State.TexCoords.push_back(Value);
    return true;
}

/** @brief 追加数值三元组(v/vn); 超限返回 false。 */
[[nodiscard]] bool appendFloat3(ParseState& State, std::vector<Float3>& Target,
                                std::span<std::string_view const> Tokens,
                                size_t LimitCount, char const* Kind)
{
    if (Target.size() >= LimitCount) {
        addDiagnostic(State, std::string(Kind) + " 数量超过上限 " + std::to_string(LimitCount));
        return false;
    }
    if (Tokens.size() < 4) {
        addDiagnostic(State, std::string(Kind) + " 缺少数值");
        return false;
    }
    Float3 Value{};
    if (!parseFloatToken(Tokens[1], Value.X) || !parseFloatToken(Tokens[2], Value.Y)
        || !parseFloatToken(Tokens[3], Value.Z)) {
        addDiagnostic(State, std::string(Kind) + " 数值解析失败");
        return false;
    }
    Target.push_back(Value);
    return true;
}

[[nodiscard]] std::string fileNameStem(std::string_view Path)
{
    size_t const Slash = Path.find_last_of('/');
    std::string_view const Base = Slash == std::string_view::npos ? Path : Path.substr(Slash + 1);
    size_t const Dot = Base.find_last_of('.');
    return Dot == std::string_view::npos ? std::string(Base) : std::string(Base.substr(0, Dot));
}

/** @brief 结果装配: 1 个含面对象 → Mesh; 多个 → Scene; 零面 → 错误。 */
[[nodiscard]] std::expected<Asset, ImportError> buildResult(ParseState& State, infra::url::Url const& Source)
{
    std::vector<ObjectBuilder*> NonEmpty;
    for (ObjectBuilder& Object : State.Objects) {
        if (!Object.Vertices.empty()) {
            NonEmpty.push_back(&Object);
        } else {
            addDiagnostic(State, "对象 '" + Object.Name + "' 无有效几何, 已丢弃");
        }
    }
    if (NonEmpty.empty()) {
        return std::unexpected(makeImportError(
            EImportErrorCode::TranslateFailed, EImportStage::Translate,
            "obj: 没有可用的几何(全部面被跳过或文件无面)"));
    }

    if (NonEmpty.size() == 1) {
        MeshData Mesh;
        Mesh.Vertices = std::move(NonEmpty[0]->Vertices);
        Mesh.Indices = std::move(NonEmpty[0]->Indices);
        Mesh.Bounds = NonEmpty[0]->Bounds;
        auto Blob = Mesh.serialize();
        if (!Blob) {
            return std::unexpected(makeImportError(
                EImportErrorCode::TranslateFailed, EImportStage::Translate,
                "obj: 网格序列化失败: " + Blob.error()));
        }
        return Asset::fromBytes(Source, EAssetType::Mesh, *Blob);
    }

    SceneData Scene;
    Scene.Name = fileNameStem(Source.path());
    for (ObjectBuilder* Object : NonEmpty) {
        SceneObject SceneObjectValue;
        SceneObjectValue.Name = Object->Name;
        SceneObjectValue.Mesh.Vertices = std::move(Object->Vertices);
        SceneObjectValue.Mesh.Indices = std::move(Object->Indices);
        SceneObjectValue.Mesh.Bounds = Object->Bounds;
        Scene.Objects.push_back(std::move(SceneObjectValue));
    }
    auto Blob = Scene.serialize();
    if (!Blob) {
        return std::unexpected(makeImportError(
            EImportErrorCode::TranslateFailed, EImportStage::Translate,
            "obj: 场景序列化失败: " + Blob.error()));
    }
    return Asset::fromBytes(Source, EAssetType::Scene, *Blob);
}

} // namespace

bool ObjTranslator::handles(infra::url::Url const& Source,
                            std::span<std::byte const> HeadBytes) const noexcept
{
    (void)HeadBytes;   // OBJ 为纯文本, 无可靠魔数: 按扩展名认领
    std::string_view const Path = Source.path();
    size_t const Dot = Path.find_last_of('.');
    if (Dot == std::string_view::npos) {
        return false;
    }
    std::string_view const Ext = Path.substr(Dot + 1);
    if (Ext.size() != 3) {
        return false;
    }
    char const Lower[3] = {
        Ext[0] >= 'A' && Ext[0] <= 'Z' ? static_cast<char>(Ext[0] - 'A' + 'a') : Ext[0],
        Ext[1] >= 'A' && Ext[1] <= 'Z' ? static_cast<char>(Ext[1] - 'A' + 'a') : Ext[1],
        Ext[2] >= 'A' && Ext[2] <= 'Z' ? static_cast<char>(Ext[2] - 'A' + 'a') : Ext[2],
    };
    return Lower[0] == 'o' && Lower[1] == 'b' && Lower[2] == 'j';
}

std::expected<Asset, ImportError>
ObjTranslator::translate(infra::url::Url Source, std::span<std::byte const> Bytes,
                         TranslateContext const& Context)
{
    if (Bytes.size() > Context.Limits.MaxSourceBytes) {
        return std::unexpected(makeImportError(
            EImportErrorCode::LimitExceeded, EImportStage::Translate,
            "obj: source exceeds MaxSourceBytes"));
    }

    ParseState State{Context};
    State.Objects.push_back(ObjectBuilder{});
    State.Current = &State.Objects.back();

    std::string_view const Text(reinterpret_cast<char const*>(Bytes.data()), Bytes.size());
    size_t LineStart = 0;
    while (LineStart <= Text.size()) {
        size_t const LineEnd = Text.find('\n', LineStart);
        std::string_view const Line = Text.substr(
            LineStart, (LineEnd == std::string_view::npos ? Text.size() : LineEnd) - LineStart);
        LineStart = LineEnd == std::string_view::npos ? Text.size() + 1 : LineEnd + 1;
        ++State.LineNumber;

        if (State.LineNumber % StopCheckInterval == 0 && Context.Stop.stop_requested()) {
            return std::unexpected(makeImportError(
                EImportErrorCode::Cancelled, EImportStage::Translate, "obj: cancelled"));
        }
        if (Line.size() > MaxLineBytes) {
            addDiagnostic(State, "行过长, 已跳过");
            continue;
        }

        // 分词(首 token = 关键字)
        size_t Cursor = 0;
        while (Cursor < Line.size() && isSpace(Line[Cursor])) {
            ++Cursor;
        }
        if (Cursor >= Line.size() || Line[Cursor] == '#') {
            continue;   // 空行/注释
        }
        std::vector<std::string_view> Tokens;
        while (Cursor < Line.size()) {
            if (isSpace(Line[Cursor])) {
                ++Cursor;
                continue;
            }
            if (Line[Cursor] == '#') {
                break;   // 行内注释
            }
            size_t const TokenStart = Cursor;
            while (Cursor < Line.size() && !isSpace(Line[Cursor]) && Line[Cursor] != '#') {
                ++Cursor;
            }
            Tokens.push_back(Line.substr(TokenStart, Cursor - TokenStart));
        }
        if (Tokens.empty()) {
            continue;
        }
        ++State.LineCount;

        std::string_view const Keyword = Tokens[0];
        if (Keyword == "v") {
            appendFloat3(State, State.Positions, Tokens,
                         Context.Limits.MaxMeshVertices, "顶点");
        } else if (Keyword == "vn") {
            appendFloat3(State, State.Normals, Tokens,
                         Context.Limits.MaxMeshVertices, "法线");
        } else if (Keyword == "vt") {
            appendTexCoord(State, Tokens, Context.Limits.MaxMeshVertices);
        } else if (Keyword == "f") {
            parseFace(State, Tokens);
        } else if (Keyword == "o" || Keyword == "g") {
            // v2: 文件使用 usemtl 时材质分组优先 —— 导出器散布的 o/g 组名
            // (如 3ds Max 的 sponza_00/…/vasegrp7, 390 个)与材质切分冲突,
            // 渲染侧按材质分组才有意义; 无 usemtl 的文件保持 v1 的 o/g 分组。
            if (Tokens.size() < 2) {
                addDiagnostic(State, std::string(Keyword) + " 缺少名称");
                continue;
            }
            if (!State.HasMaterials) {
                std::string Error;
                if (!selectObject(State, std::string(Tokens[1]), Error)) {
                    addDiagnostic(State, std::move(Error));
                }
            }
        } else if (Keyword == "usemtl") {
            // v2: usemtl 成为材质分组边界 —— 按材质名切分/合并对象(同名
            // 材质跨组合并; 多材质文件产出 SceneData, 每对象名 = 材质名,
            // 消费方经同名材质库条目接贴图)。
            if (Tokens.size() >= 2 && Tokens[1] != State.LastMaterial) {
                State.LastMaterial = std::string(Tokens[1]);
                State.HasMaterials = true;
                std::string Error;
                if (!selectObject(State, State.LastMaterial, Error)) {
                    addDiagnostic(State, std::move(Error));
                }
            }
        } else if (Keyword == "s" || Keyword == "mtllib") {
            // 平滑组/材质库: v1 记诊断一次
            if (Tokens.size() >= 2) {
                addDiagnostic(State, std::string(Keyword) + " 语句(v1 忽略语义)");
            }
        }
        // 其余关键字(P/Mg/l/p 等曲线面): 静默忽略 —— OBJ 扩展面保持宽容
    }

    return buildResult(State, Source);
}

} // namespace infra::asset

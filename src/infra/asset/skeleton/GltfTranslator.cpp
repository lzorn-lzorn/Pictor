// ============================================================================
// GltfTranslator.cpp — glTF 2.0 → CharacterAsset 翻译实现
// ============================================================================
//
// 映射规则与安全契约见 GltfTranslator.hpp 头注释。实现要点:
//   * 解析经 tinygltf v3 C API(tg3_parse_auto; 无 fs 回调, 无图像解码);
//   * 访问器读取统一经 AccessorCursor 复检边界(组件大小/元素数/步长);
//   * 全部错误走 ImportError 值通道; 可恢复问题(稀疏访问器/坏通道/超
//     范围关节)记入诊断并跳过, 不中断整体导入;
//   * STEP 插值展开为保持段(确定性), CUBICSPLINE 不支持(诊断跳过)。

#include <infra/asset/skeleton/GltfTranslator.hpp>

#include <infra/asset/skeleton/AnimationClipData.hpp>
#include <infra/asset/skeleton/CharacterAsset.hpp>
#include <infra/asset/skeleton/SkeletonData.hpp>
#include <infra/asset/skeleton/SkinnedMeshData.hpp>

#include <tiny_gltf_v3.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace infra::skeleton {

namespace {

inline constexpr size_t MaxDiagnostics = 100;
inline constexpr uint64_t MinParseBudgetBytes = 16ull << 20;
inline constexpr uint64_t MaxParseBudgetBytes = 1ull << 30;

using namespace infra::asset;

/** @brief 追加诊断(上限后截断, 截断只提示一次)。 */
struct DiagSink {
    TranslateContext const& Context;
    size_t Count{0};
    bool Overflowed{false};

    void push(std::string Message)
    {
        if (Count >= MaxDiagnostics) {
            if (!Overflowed) {
                Overflowed = true;
                Context.Diagnostics.push_back(
                    "gltf.character: 诊断过多, 后续告警已截断");
            }
            return;
        }
        ++Count;
        Context.Diagnostics.push_back("gltf.character: " + std::move(Message));
    }
};

/** @brief tg3_str → std::string(空指针视为空串)。 */
[[nodiscard]] std::string tgString(tg3_str const& Text)
{
    if (!Text.data || Text.len == 0) {
        return {};
    }
    return std::string(Text.data, Text.len);
}

[[nodiscard]] bool tgEquals(tg3_str const& Text, char const* Literal)
{
    return tg3_str_equals_cstr(Text, Literal) != 0;
}

/** @brief 节点缺省名: 空名 → "bone<i>"。 */
[[nodiscard]] std::string nodeName(tg3_node const& Node, int32_t Index)
{
    std::string Name = tgString(Node.name);
    if (Name.empty()) {
        Name = "bone" + std::to_string(Index);
    }
    return Name;
}

// ========================= 访问器读取 =========================

/**
 * @brief 访问器读取游标: 解析 bufferView/buffer/步长并复检边界。
 */
struct AccessorCursor {
    tg3_model const* Model{nullptr};
    tg3_accessor const* Accessor{nullptr};
    tg3_buffer_view const* View{nullptr};
    tg3_buffer const* Buffer{nullptr};
    size_t Base{0};          // 元素 0 在 buffer 内的绝对字节偏移
    size_t Stride{0};        // 元素间字节步长
    size_t ElementSize{0};
    bool Valid{false};
};

/**
 * @brief 构造访问器游标(含稀疏拒绝与边界复检); 失败返回诊断。
 */
[[nodiscard]] std::expected<AccessorCursor, std::string>
makeCursor(tg3_model const& Model, int32_t AccessorIndex)
{
    AccessorCursor Cursor;
    if (AccessorIndex < 0
        || static_cast<uint32_t>(AccessorIndex) >= Model.accessors_count) {
        return std::unexpected("accessor index out of range");
    }
    tg3_accessor const& Accessor = Model.accessors[AccessorIndex];
    if (Accessor.sparse.is_sparse) {
        return std::unexpected("sparse accessors are not supported (v1)");
    }
    if (Accessor.buffer_view < 0
        || static_cast<uint32_t>(Accessor.buffer_view) >= Model.buffer_views_count) {
        return std::unexpected("accessor has no usable bufferView");
    }
    tg3_buffer_view const& View = Model.buffer_views[Accessor.buffer_view];
    if (View.buffer < 0 || static_cast<uint32_t>(View.buffer) >= Model.buffers_count) {
        return std::unexpected("bufferView references an out-of-range buffer");
    }
    tg3_buffer const& Buffer = Model.buffers[View.buffer];

    int32_t const ComponentSize = tg3_component_size(Accessor.component_type);
    int32_t const ComponentCount = tg3_num_components(Accessor.type);
    if (ComponentSize < 0 || ComponentCount < 0) {
        return std::unexpected("unsupported accessor component type");
    }
    Cursor.Model = &Model;
    Cursor.Accessor = &Accessor;
    Cursor.View = &View;
    Cursor.Buffer = &Buffer;
    Cursor.ElementSize = static_cast<size_t>(ComponentSize) * static_cast<size_t>(ComponentCount);
    Cursor.Base = static_cast<size_t>(View.byte_offset) + static_cast<size_t>(Accessor.byte_offset);
    Cursor.Stride = View.byte_stride > 0 ? static_cast<size_t>(View.byte_stride)
                                         : Cursor.ElementSize;

    size_t const Count = static_cast<size_t>(Accessor.count);
    if (Count > 0) {
        size_t const Need = Cursor.Base + (Count - 1) * Cursor.Stride + Cursor.ElementSize;
        if (Need > Buffer.data.count) {
            return std::unexpected("accessor byte range exceeds buffer size");
        }
        if (Cursor.Base > Buffer.data.count) {
            return std::unexpected("accessor byte offset exceeds buffer size");
        }
    } else if (Cursor.Base > Buffer.data.count) {
        return std::unexpected("accessor byte offset exceeds buffer size");
    }
    Cursor.Valid = true;
    return Cursor;
}

[[nodiscard]] float readF32(AccessorCursor const& Cursor, size_t Element, size_t Component)
{
    size_t const Offset = Cursor.Base + Element * Cursor.Stride + Component * 4;
    float Value = 0.0f;
    std::memcpy(&Value, Cursor.Buffer->data.data + Offset, sizeof(Value));
    return Value;
}

[[nodiscard]] uint32_t readU32(AccessorCursor const& Cursor, size_t Element, size_t Component)
{
    size_t const Offset = Cursor.Base + Element * Cursor.Stride + Component * 4;
    uint32_t Value = 0;
    std::memcpy(&Value, Cursor.Buffer->data.data + Offset, sizeof(Value));
    return Value;
}

[[nodiscard]] uint16_t readU16(AccessorCursor const& Cursor, size_t Element, size_t Component)
{
    size_t const Offset = Cursor.Base + Element * Cursor.Stride + Component * 2;
    uint16_t Value = 0;
    std::memcpy(&Value, Cursor.Buffer->data.data + Offset, sizeof(Value));
    return Value;
}

[[nodiscard]] uint8_t readU8(AccessorCursor const& Cursor, size_t Element, size_t Component)
{
    return Cursor.Buffer->data.data[Cursor.Base + Element * Cursor.Stride + Component];
}

// ========================= 骨架 / 网格装配 =========================

/**
 * @brief 由第一个 skin 构建 SkeletonData(父索引经节点层级推导)。
 */
[[nodiscard]] std::expected<SkeletonData, std::string>
buildSkeleton(tg3_model const& Model, tg3_skin const& Skin, size_t MaxBones)
{
    if (Skin.joints_count == 0) {
        return std::unexpected("skin has no joints");
    }
    if (Skin.joints_count > MaxBones) {
        return std::unexpected("joint count exceeds resource limit");
    }

    // 节点 → 父节点映射(扫描所有节点的 children 数组)
    std::vector<int32_t> ParentOf(Model.nodes_count, -1);
    for (uint32_t NodeIndex = 0; NodeIndex < Model.nodes_count; ++NodeIndex) {
        tg3_node const& Node = Model.nodes[NodeIndex];
        for (uint32_t ChildIndex = 0; ChildIndex < Node.children_count; ++ChildIndex) {
            int32_t const Child = Node.children[ChildIndex];
            if (Child >= 0 && static_cast<uint32_t>(Child) < Model.nodes_count) {
                ParentOf[static_cast<size_t>(Child)] = static_cast<int32_t>(NodeIndex);
            }
        }
    }

    SkeletonData Out;
    Out.Name = tgString(Skin.name);
    Out.BoneNames.reserve(Skin.joints_count);
    Out.Parents.reserve(Skin.joints_count);
    Out.BindPoses.resize(Skin.joints_count);   // v1: 单位绑定姿态

    for (uint32_t JointIndex = 0; JointIndex < Skin.joints_count; ++JointIndex) {
        int32_t const NodeIndex = Skin.joints[JointIndex];
        if (NodeIndex < 0 || static_cast<uint32_t>(NodeIndex) >= Model.nodes_count) {
            return std::unexpected("joint references an out-of-range node");
        }
        Out.BoneNames.push_back(nodeName(Model.nodes[NodeIndex], NodeIndex));

        int32_t Parent = -1;
        if (NodeIndex >= 0 && static_cast<size_t>(NodeIndex) < ParentOf.size()
            && ParentOf[static_cast<size_t>(NodeIndex)] >= 0) {
            int32_t const ParentNode = ParentOf[static_cast<size_t>(NodeIndex)];
            for (uint32_t Candidate = 0; Candidate < Skin.joints_count; ++Candidate) {
                if (Skin.joints[Candidate] == ParentNode) {
                    Parent = static_cast<int32_t>(Candidate);
                    break;
                }
            }
        }
        Out.Parents.push_back(Parent);
    }
    return Out;
}

/**
 * @brief 由 primitive 构建 SkinnedMeshData(必需 POSITION/JOINTS_0/WEIGHTS_0)。
 */
[[nodiscard]] std::expected<SkinnedMeshData, std::string>
buildMesh(tg3_model const& Model, tg3_primitive const& Primitive,
          ResourceLimits const& Limits, DiagSink& Diag)
{
    int32_t PositionAccessor = -1;
    int32_t NormalAccessor = -1;
    int32_t TexCoordAccessor = -1;
    int32_t JointsAccessor = -1;
    int32_t WeightsAccessor = -1;
    for (uint32_t Attr = 0; Attr < Primitive.attributes_count; ++Attr) {
        tg3_str_int_pair const& Pair = Primitive.attributes[Attr];
        if (tgEquals(Pair.key, "POSITION")) {
            PositionAccessor = Pair.value;
        } else if (tgEquals(Pair.key, "NORMAL")) {
            NormalAccessor = Pair.value;
        } else if (tgEquals(Pair.key, "TEXCOORD_0")) {
            TexCoordAccessor = Pair.value;
        } else if (tgEquals(Pair.key, "JOINTS_0")) {
            JointsAccessor = Pair.value;
        } else if (tgEquals(Pair.key, "WEIGHTS_0")) {
            WeightsAccessor = Pair.value;
        }
    }
    if (PositionAccessor < 0 || JointsAccessor < 0 || WeightsAccessor < 0) {
        return std::unexpected(
            "primitive lacks POSITION/JOINTS_0/WEIGHTS_0 (not skinned)");
    }

    std::expected<AccessorCursor, std::string> PositionCursor =
        makeCursor(Model, PositionAccessor);
    std::expected<AccessorCursor, std::string> JointsCursor =
        makeCursor(Model, JointsAccessor);
    std::expected<AccessorCursor, std::string> WeightsCursor =
        makeCursor(Model, WeightsAccessor);
    if (!PositionCursor || !JointsCursor || !WeightsCursor) {
        return std::unexpected("primitive attribute accessor: "
                               + (!PositionCursor ? PositionCursor.error()
                                  : (!JointsCursor ? JointsCursor.error()
                                                   : WeightsCursor.error())));
    }
    if (PositionCursor->Accessor->component_type != TG3_COMPONENT_TYPE_FLOAT
        || PositionCursor->Accessor->type != TG3_TYPE_VEC3) {
        return std::unexpected("POSITION must be VEC3 float");
    }
    if (JointsCursor->Accessor->type != TG3_TYPE_VEC4
        || (JointsCursor->Accessor->component_type != TG3_COMPONENT_TYPE_UNSIGNED_BYTE
            && JointsCursor->Accessor->component_type != TG3_COMPONENT_TYPE_UNSIGNED_SHORT)) {
        return std::unexpected("JOINTS_0 must be VEC4 unsigned byte/short");
    }
    if (WeightsCursor->Accessor->type != TG3_TYPE_VEC4
        || (WeightsCursor->Accessor->component_type != TG3_COMPONENT_TYPE_FLOAT
            && WeightsCursor->Accessor->component_type != TG3_COMPONENT_TYPE_UNSIGNED_BYTE
            && WeightsCursor->Accessor->component_type != TG3_COMPONENT_TYPE_UNSIGNED_SHORT)) {
        return std::unexpected("WEIGHTS_0 must be VEC4 float or normalized u8/u16");
    }
    if (WeightsCursor->Accessor->component_type != TG3_COMPONENT_TYPE_FLOAT
        && !WeightsCursor->Accessor->normalized) {
        return std::unexpected("WEIGHTS_0 integer components must be normalized");
    }

    size_t const VertexCount = static_cast<size_t>(PositionCursor->Accessor->count);
    if (VertexCount == 0) {
        return std::unexpected("primitive has no vertices");
    }
    if (VertexCount > Limits.MaxMeshVertices) {
        return std::unexpected("vertex count exceeds MaxMeshVertices");
    }
    if (JointsCursor->Accessor->count != PositionCursor->Accessor->count
        || WeightsCursor->Accessor->count != PositionCursor->Accessor->count) {
        return std::unexpected("JOINTS_0/WEIGHTS_0 count must match POSITION count");
    }

    SkinnedMeshData Mesh;
    Mesh.Positions.reserve(VertexCount * 3);
    Mesh.Normals.reserve(VertexCount * 3);
    Mesh.Uvs.reserve(VertexCount * 2);
    Mesh.BoneIndices.reserve(VertexCount);
    Mesh.BoneWeights.reserve(VertexCount * 4);
    for (size_t Vertex = 0; Vertex < VertexCount; ++Vertex) {
        for (size_t Component = 0; Component < 3; ++Component) {
            Mesh.Positions.push_back(readF32(*PositionCursor, Vertex, Component));
        }
        uint32_t Packed = 0;
        for (size_t Component = 0; Component < 4; ++Component) {
            uint32_t Joint = 0;
            if (JointsCursor->Accessor->component_type == TG3_COMPONENT_TYPE_UNSIGNED_BYTE) {
                Joint = readU8(*JointsCursor, Vertex, Component);
            } else {
                Joint = readU16(*JointsCursor, Vertex, Component);
                if (Joint > 255) {
                    Diag.push("JOINTS_0 关节索引 " + std::to_string(Joint)
                              + " 超出 u8 范围, 已钳制为 255");
                    Joint = 255;
                }
            }
            Packed |= Joint << (Component * 8);
        }
        Mesh.BoneIndices.push_back(Packed);
        for (size_t Component = 0; Component < 4; ++Component) {
            float Weight = 0.0f;
            if (WeightsCursor->Accessor->component_type == TG3_COMPONENT_TYPE_FLOAT) {
                Weight = readF32(*WeightsCursor, Vertex, Component);
            } else if (WeightsCursor->Accessor->component_type
                       == TG3_COMPONENT_TYPE_UNSIGNED_BYTE) {
                Weight = static_cast<float>(readU8(*WeightsCursor, Vertex, Component)) / 255.0f;
            } else {
                Weight = static_cast<float>(readU16(*WeightsCursor, Vertex, Component)) / 65535.0f;
            }
            Mesh.BoneWeights.push_back(Weight);
        }
    }

    if (NormalAccessor >= 0) {
        std::expected<AccessorCursor, std::string> Cursor = makeCursor(Model, NormalAccessor);
        if (!Cursor || Cursor->Accessor->component_type != TG3_COMPONENT_TYPE_FLOAT
            || Cursor->Accessor->type != TG3_TYPE_VEC3
            || Cursor->Accessor->count != static_cast<uint64_t>(VertexCount)) {
            Diag.push("NORMAL 不可用(VEC3 float/数量一致), 已补零");
        } else {
            for (size_t Vertex = 0; Vertex < VertexCount; ++Vertex) {
                for (size_t Component = 0; Component < 3; ++Component) {
                    Mesh.Normals.push_back(readF32(*Cursor, Vertex, Component));
                }
            }
        }
    }
    if (Mesh.Normals.size() != VertexCount * 3) {
        Mesh.Normals.assign(VertexCount * 3, 0.0f);
    }

    if (TexCoordAccessor >= 0) {
        std::expected<AccessorCursor, std::string> Cursor = makeCursor(Model, TexCoordAccessor);
        if (!Cursor || Cursor->Accessor->component_type != TG3_COMPONENT_TYPE_FLOAT
            || Cursor->Accessor->type != TG3_TYPE_VEC2
            || Cursor->Accessor->count != static_cast<uint64_t>(VertexCount)) {
            Diag.push("TEXCOORD_0 不可用(VEC2 float/数量一致), 已补零");
        } else {
            for (size_t Vertex = 0; Vertex < VertexCount; ++Vertex) {
                Mesh.Uvs.push_back(readF32(*Cursor, Vertex, 0));
                Mesh.Uvs.push_back(readF32(*Cursor, Vertex, 1));
            }
        }
    }
    if (Mesh.Uvs.size() != VertexCount * 2) {
        Mesh.Uvs.assign(VertexCount * 2, 0.0f);
    }

    if (Primitive.indices >= 0) {
        std::expected<AccessorCursor, std::string> Cursor =
            makeCursor(Model, Primitive.indices);
        if (!Cursor || Cursor->Accessor->type != TG3_TYPE_SCALAR
            || (Cursor->Accessor->component_type != TG3_COMPONENT_TYPE_UNSIGNED_BYTE
                && Cursor->Accessor->component_type != TG3_COMPONENT_TYPE_UNSIGNED_SHORT
                && Cursor->Accessor->component_type != TG3_COMPONENT_TYPE_UNSIGNED_INT)) {
            Diag.push("indices 不可用(SCALAR u8/u16/u32), 已留空");
        } else {
            size_t const IndexCount = static_cast<size_t>(Cursor->Accessor->count);
            if (IndexCount > Limits.MaxMeshIndices) {
                return std::unexpected("index count exceeds MaxMeshIndices");
            }
            Mesh.Indices.reserve(IndexCount);
            for (size_t Index = 0; Index < IndexCount; ++Index) {
                uint32_t Value = 0;
                if (Cursor->Accessor->component_type == TG3_COMPONENT_TYPE_UNSIGNED_BYTE) {
                    Value = readU8(*Cursor, Index, 0);
                } else if (Cursor->Accessor->component_type
                           == TG3_COMPONENT_TYPE_UNSIGNED_SHORT) {
                    Value = readU16(*Cursor, Index, 0);
                } else {
                    Value = readU32(*Cursor, Index, 0);
                }
                if (Value >= VertexCount) {
                    return std::unexpected("index value exceeds vertex count");
                }
                Mesh.Indices.push_back(Value);
            }
        }
    }
    return Mesh;
}

// ========================= 动画装配 =========================

/**
 * @brief STEP 插值展开: 每个键复制到下一键前 1e-4 段长处(确定性)。
 */
template <typename Key>
void expandStepKeys(std::vector<Key>& Keys)
{
    if (Keys.size() < 2) {
        return;
    }
    std::vector<Key> Out;
    Out.reserve(Keys.size() * 2);
    for (size_t Index = 0; Index + 1 < Keys.size(); ++Index) {
        Out.push_back(Keys[Index]);
        float const Delta = (Keys[Index + 1].Time - Keys[Index].Time) * 1e-4f;
        if (Delta > 0.0f && Keys[Index + 1].Time - Delta > Keys[Index].Time) {
            Key Hold = Keys[Index];
            Hold.Time = Keys[Index + 1].Time - Delta;
            Out.push_back(Hold);
        }
    }
    Out.push_back(Keys.back());
    Keys = std::move(Out);
}

/** @brief 时间严格递增校验(键内 Time 有限)。 */
template <typename Key>
bool strictlyIncreasing(std::vector<Key> const& Keys)
{
    for (size_t Index = 0; Index < Keys.size(); ++Index) {
        if (!std::isfinite(Keys[Index].Time)) {
            return false;
        }
        if (Index > 0 && Keys[Index].Time <= Keys[Index - 1].Time) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] std::expected<AnimationClipData, std::string>
buildClip(tg3_model const& Model, tg3_animation const& Animation, uint32_t ClipIndex,
          std::vector<int32_t> const& NodeToBone, ResourceLimits const& Limits,
          DiagSink& Diag)
{
    struct ChannelBuilder {
        uint32_t BoneIndex{0};
        std::vector<Keyframe3> PositionKeys;
        std::vector<Keyframe4> RotationKeys;
        std::vector<Keyframe3> ScaleKeys;
    };

    AnimationClipData Out;
    Out.Name = tgString(Animation.name);
    if (Out.Name.empty()) {
        Out.Name = "clip" + std::to_string(ClipIndex);
    }

    std::vector<ChannelBuilder> Builders;
    Builders.reserve(std::min<size_t>(Animation.channels_count, 64));
    for (uint32_t ChannelIndex = 0; ChannelIndex < Animation.channels_count; ++ChannelIndex) {
        tg3_animation_channel const& Channel = Animation.channels[ChannelIndex];
        if (Channel.sampler < 0
            || static_cast<uint32_t>(Channel.sampler) >= Animation.samplers_count) {
            Diag.push("动画 '" + Out.Name + "': 通道采样器索引越界, 已跳过");
            continue;
        }
        int32_t const NodeIndex = Channel.target.node;
        if (NodeIndex < 0 || static_cast<uint32_t>(NodeIndex) >= Model.nodes_count) {
            Diag.push("动画 '" + Out.Name + "': 通道目标节点越界, 已跳过");
            continue;
        }
        int32_t const BoneIndex = NodeToBone[static_cast<size_t>(NodeIndex)];
        if (BoneIndex < 0) {
            Diag.push("动画 '" + Out.Name + "': 目标节点 '" + nodeName(Model.nodes[NodeIndex], NodeIndex)
                      + "' 不是关节, 已跳过");
            continue;
        }
        bool const IsTranslation = tgEquals(Channel.target.path, "translation");
        bool const IsRotation = tgEquals(Channel.target.path, "rotation");
        bool const IsScale = tgEquals(Channel.target.path, "scale");
        if (!IsTranslation && !IsRotation && !IsScale) {
            Diag.push("动画 '" + Out.Name + "': 不支持的通道路径(仅 translation/rotation/scale), 已跳过");
            continue;
        }

        tg3_animation_sampler const& Sampler = Animation.samplers[Channel.sampler];
        if (tgEquals(Sampler.interpolation, "CUBICSPLINE")) {
            Diag.push("动画 '" + Out.Name + "': CUBICSPLINE 插值 v1 不支持, 已跳过");
            continue;
        }

        std::expected<AccessorCursor, std::string> InputCursor =
            makeCursor(Model, Sampler.input);
        std::expected<AccessorCursor, std::string> OutputCursor =
            makeCursor(Model, Sampler.output);
        if (!InputCursor || !OutputCursor) {
            Diag.push("动画 '" + Out.Name + "': 采样器访问器不可用("
                      + (!InputCursor ? InputCursor.error() : OutputCursor.error()) + "), 已跳过");
            continue;
        }
        if (InputCursor->Accessor->component_type != TG3_COMPONENT_TYPE_FLOAT
            || InputCursor->Accessor->type != TG3_TYPE_SCALAR) {
            Diag.push("动画 '" + Out.Name + "': 时间访问器必须为 SCALAR float, 已跳过");
            continue;
        }
        if (OutputCursor->Accessor->component_type != TG3_COMPONENT_TYPE_FLOAT) {
            Diag.push("动画 '" + Out.Name + "': 输出访问器必须为 float, 已跳过");
            continue;
        }
        int32_t const ExpectedType = IsRotation ? TG3_TYPE_VEC4 : TG3_TYPE_VEC3;
        if (OutputCursor->Accessor->type != ExpectedType) {
            Diag.push("动画 '" + Out.Name + "': 输出维度与路径不符, 已跳过");
            continue;
        }
        if (InputCursor->Accessor->count != OutputCursor->Accessor->count) {
            Diag.push("动画 '" + Out.Name + "': 输入/输出关键帧数量不一致, 已跳过");
            continue;
        }
        if (InputCursor->Accessor->count == 0) {
            Diag.push("动画 '" + Out.Name + "': 空关键帧通道, 已跳过");
            continue;
        }
        if (static_cast<size_t>(InputCursor->Accessor->count) > Limits.MaxMeshVertices) {
            return std::unexpected("animation key count exceeds resource limit");
        }

        ChannelBuilder* Builder = nullptr;
        for (ChannelBuilder& Existing : Builders) {
            if (Existing.BoneIndex == static_cast<uint32_t>(BoneIndex)) {
                Builder = &Existing;
                break;
            }
        }
        if (!Builder) {
            if (Builders.size() >= Limits.MaxSceneObjects) {
                return std::unexpected("channel count exceeds resource limit");
            }
            Builders.push_back(ChannelBuilder{});
            Builders.back().BoneIndex = static_cast<uint32_t>(BoneIndex);
            Builder = &Builders.back();
        }

        size_t const KeyCount = static_cast<size_t>(InputCursor->Accessor->count);
        if (IsRotation) {
            std::vector<Keyframe4> Keys;
            Keys.reserve(KeyCount);
            for (size_t Key = 0; Key < KeyCount; ++Key) {
                float const X = readF32(*OutputCursor, Key, 0);
                float const Y = readF32(*OutputCursor, Key, 1);
                float const Z = readF32(*OutputCursor, Key, 2);
                float const W = readF32(*OutputCursor, Key, 3);
                float const Length = std::sqrt(X * X + Y * Y + Z * Z + W * W);
                float const Scale = Length > 1e-12f ? 1.0f / Length : 1.0f;
                Keys.push_back(Keyframe4{readF32(*InputCursor, Key, 0), X * Scale,
                                         Y * Scale, Z * Scale, W * Scale});
            }
            if (tgEquals(Sampler.interpolation, "STEP")) {
                expandStepKeys(Keys);
            }
            if (!strictlyIncreasing(Keys)) {
                Diag.push("动画 '" + Out.Name + "': 旋转键时间非严格递增, 已跳过");
                continue;
            }
            Builder->RotationKeys.insert(Builder->RotationKeys.end(), Keys.begin(), Keys.end());
        } else {
            std::vector<Keyframe3> Keys;
            Keys.reserve(KeyCount);
            for (size_t Key = 0; Key < KeyCount; ++Key) {
                Keys.push_back(Keyframe3{readF32(*InputCursor, Key, 0),
                                         readF32(*OutputCursor, Key, 0),
                                         readF32(*OutputCursor, Key, 1),
                                         readF32(*OutputCursor, Key, 2)});
            }
            if (tgEquals(Sampler.interpolation, "STEP")) {
                expandStepKeys(Keys);
            }
            if (!strictlyIncreasing(Keys)) {
                Diag.push("动画 '" + Out.Name + "': 位置/缩放键时间非严格递增, 已跳过");
                continue;
            }
            if (IsTranslation) {
                Builder->PositionKeys.insert(Builder->PositionKeys.end(), Keys.begin(), Keys.end());
            } else {
                Builder->ScaleKeys.insert(Builder->ScaleKeys.end(), Keys.begin(), Keys.end());
            }
        }
    }

    float MaxTime = 0.0f;
    for (ChannelBuilder const& Builder : Builders) {
        for (Keyframe3 const& Key : Builder.PositionKeys) {
            MaxTime = std::max(MaxTime, Key.Time);
        }
        for (Keyframe4 const& Key : Builder.RotationKeys) {
            MaxTime = std::max(MaxTime, Key.Time);
        }
        for (Keyframe3 const& Key : Builder.ScaleKeys) {
            MaxTime = std::max(MaxTime, Key.Time);
        }
        BoneChannel Channel;
        Channel.BoneIndex = Builder.BoneIndex;
        Channel.PositionKeys = Builder.PositionKeys;
        Channel.RotationKeys = Builder.RotationKeys;
        Channel.ScaleKeys = Builder.ScaleKeys;
        Out.Channels.push_back(std::move(Channel));
    }
    Out.Duration = MaxTime;
    return Out;
}

[[nodiscard]] std::string firstParseError(tg3_error_stack const& Errors)
{
    if (Errors.count == 0 || !Errors.entries) {
        return "unknown parse error";
    }
    tg3_error_entry const& Entry = Errors.entries[0];
    std::string Message = Entry.message ? Entry.message : "(no message)";
    Message += " [code " + std::to_string(static_cast<int32_t>(Entry.code)) + "]";
    return Message;
}

} // namespace

// ========================= 翻译器接口 =========================

bool GltfTranslator::handles(infra::Url const& Source,
                             std::span<std::byte const> HeadBytes) const noexcept
{
    // glTF 魔数('glTF', 小端 0x46546C67)
    if (HeadBytes.size() >= 4
        && static_cast<uint8_t>(HeadBytes[0]) == 0x67
        && static_cast<uint8_t>(HeadBytes[1]) == 0x6C
        && static_cast<uint8_t>(HeadBytes[2]) == 0x54
        && static_cast<uint8_t>(HeadBytes[3]) == 0x46) {
        return true;
    }
    std::string_view const Path = Source.path();
    size_t const Dot = Path.find_last_of('.');
    if (Dot == std::string_view::npos) {
        return false;
    }
    std::string_view const Ext = Path.substr(Dot + 1);
    auto Lower = [](char C) noexcept -> char {
        return C >= 'A' && C <= 'Z' ? static_cast<char>(C - 'A' + 'a') : C;
    };
    if (Ext.size() == 4) {
        return Lower(Ext[0]) == 'g' && Lower(Ext[1]) == 'l' && Lower(Ext[2]) == 't'
            && Lower(Ext[3]) == 'f';
    }
    if (Ext.size() == 3) {
        return Lower(Ext[0]) == 'g' && Lower(Ext[1]) == 'l' && Lower(Ext[2]) == 'b';
    }
    return false;
}

std::expected<Asset, ImportError>
GltfTranslator::translate(infra::Url Source, std::span<std::byte const> Bytes,
                          TranslateContext const& Context)
{
    if (Bytes.size() > Context.Limits.MaxSourceBytes) {
        return std::unexpected(makeImportError(
            EImportErrorCode::LimitExceeded, EImportStage::Translate,
            "gltf.character: source exceeds MaxSourceBytes"));
    }
    if (Bytes.empty()) {
        return std::unexpected(makeImportError(
            EImportErrorCode::InvalidInput, EImportStage::Translate,
            "gltf.character: empty source"));
    }
    if (Context.Stop.stop_requested()) {
        return std::unexpected(makeImportError(
            EImportErrorCode::Cancelled, EImportStage::Translate,
            "gltf.character: cancelled"));
    }

    tg3_parse_options Options;
    tg3_parse_options_init(&Options);
    Options.memory.memory_budget = std::clamp<uint64_t>(
        static_cast<uint64_t>(Bytes.size()) * 8, MinParseBudgetBytes, MaxParseBudgetBytes);
    Options.images_as_is = 1;   // 不解码图像(角色管线不需要贴图数据)
    // fs 回调保持空: 外部 buffer/image URI 被 tinygltf 显式拒绝(无路径逃逸)

    tinygltf3::Model Model;
    tinygltf3::ErrorStack Errors;
    tg3_error_code const Code = tg3_parse_auto(
        Model.get(), Errors.get(), reinterpret_cast<uint8_t const*>(Bytes.data()),
        Bytes.size(), "", 0, &Options);
    if (Code != TG3_OK || Errors.has_error()) {
        return std::unexpected(makeImportError(
            EImportErrorCode::TranslateFailed, EImportStage::Translate,
            "gltf.character: glTF 解析失败: " + firstParseError(*Errors.get())));
    }
    if (Context.Stop.stop_requested()) {
        return std::unexpected(makeImportError(
            EImportErrorCode::Cancelled, EImportStage::Translate,
            "gltf.character: cancelled"));
    }

    tg3_model const* Parsed = Model.get();
    DiagSink Diag{Context};

    // —— 骨架: 第一个 skin ——
    if (Parsed->skins_count == 0) {
        return std::unexpected(makeImportError(
            EImportErrorCode::TranslateFailed, EImportStage::Translate,
            "gltf.character: 源文件不含 skin"));
    }
    std::expected<SkeletonData, std::string> Skeleton =
        buildSkeleton(*Parsed, Parsed->skins[0], Context.Limits.MaxSceneObjects);
    if (!Skeleton) {
        return std::unexpected(makeImportError(
            EImportErrorCode::TranslateFailed, EImportStage::Translate,
            "gltf.character: 骨架构建失败: " + Skeleton.error()));
    }

    CharacterAsset Character;
    Character.Skeleton = std::move(*Skeleton);

    // —— 蒙皮网格: 第一个具备蒙皮属性的 primitive ——
    for (uint32_t MeshIndex = 0; MeshIndex < Parsed->meshes_count; ++MeshIndex) {
        if (Context.Stop.stop_requested()) {
            return std::unexpected(makeImportError(
                EImportErrorCode::Cancelled, EImportStage::Translate,
                "gltf.character: cancelled"));
        }
        tg3_mesh const& Mesh = Parsed->meshes[MeshIndex];
        bool Added = false;
        for (uint32_t PrimitiveIndex = 0; PrimitiveIndex < Mesh.primitives_count;
             ++PrimitiveIndex) {
            std::expected<SkinnedMeshData, std::string> Built =
                buildMesh(*Parsed, Mesh.primitives[PrimitiveIndex], Context.Limits, Diag);
            if (Built) {
                Character.Meshes.push_back(std::move(*Built));
                Added = true;
                break;
            }
            if (Built.error().find("MaxMesh") != std::string::npos
                || Built.error().find("resource limit") != std::string::npos) {
                return std::unexpected(makeImportError(
                    EImportErrorCode::LimitExceeded, EImportStage::Translate,
                    "gltf.character: " + Built.error()));
            }
            Diag.push("网格 " + std::to_string(MeshIndex) + " primitive "
                      + std::to_string(PrimitiveIndex) + ": " + Built.error());
        }
        if (Added) {
            break;   // v1: 仅导入第一个蒙皮 primitive
        }
    }
    if (Character.Meshes.empty()) {
        Diag.push("未找到带 JOINTS_0/WEIGHTS_0 的 primitive, 网格集为空");
    }

    // —— 动画: 节点 → 骨骼索引映射(首个 skin 的 joints) ——
    std::vector<int32_t> NodeToBone(Parsed->nodes_count, -1);
    {
        tg3_skin const& Skin = Parsed->skins[0];
        for (uint32_t JointIndex = 0; JointIndex < Skin.joints_count; ++JointIndex) {
            int32_t const NodeIndex = Skin.joints[JointIndex];
            if (NodeIndex >= 0 && static_cast<uint32_t>(NodeIndex) < Parsed->nodes_count) {
                NodeToBone[NodeIndex] = static_cast<int32_t>(JointIndex);
            }
        }
    }
    Character.Clips.reserve(Parsed->animations_count);
    for (uint32_t AnimationIndex = 0; AnimationIndex < Parsed->animations_count;
         ++AnimationIndex) {
        if (Context.Stop.stop_requested()) {
            return std::unexpected(makeImportError(
                EImportErrorCode::Cancelled, EImportStage::Translate,
                "gltf.character: cancelled"));
        }
        std::expected<AnimationClipData, std::string> Clip = buildClip(
            *Parsed, Parsed->animations[AnimationIndex], AnimationIndex, NodeToBone,
            Context.Limits, Diag);
        if (!Clip) {
            return std::unexpected(makeImportError(
                EImportErrorCode::TranslateFailed, EImportStage::Translate,
                "gltf.character: 动画构建失败: " + Clip.error()));
        }
        Character.Clips.push_back(std::move(*Clip));
    }

    std::expected<std::vector<std::byte>, std::string> Blob = Character.serialize();
    if (!Blob) {
        return std::unexpected(makeImportError(
            EImportErrorCode::TranslateFailed, EImportStage::Translate,
            "gltf.character: 角色序列化失败: " + Blob.error()));
    }
    return Asset::fromBytes(std::move(Source), EAssetType::Skeleton, *Blob);
}

} // namespace infra::skeleton

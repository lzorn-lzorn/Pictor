// ============================================================================
// ShaderReflect.cpp — 构建期 SPIR-V 反射工具(生成 ShaderManifest.generated.inc)
// ============================================================================
//
// 运行时机: 构建期(cmake/MirfakShaders.cmake 在 DXC 编译 SPIR-V 之后调用本
// 工具; 由可执行 target MirfakShaderReflect 提供)。运行时库 mirfak 不链接
// 本工具, 也不依赖 DXC —— 输入是已生成的 .spv 二进制, 只读解析。
//
// 职责:
//   * 解析各着色器变体的 SPIR-V(纯手写解析器, 不依赖 SPIRV-Tools);
//   * 反射: 入口点列表(OpEntryPoint 的执行模型 + 名字)、描述符绑定
//     (DescriptorSet= / Binding= / 存储类 → UBO / 合成采样器 / StorageBuffer
//     等分类)、UBO 成员(OpMemberName + Offset 装饰 → 名字/偏移/大小)、
//     push constant(OpTypeStruct + PushConstant 变量 → 大小与成员偏移)、
//     输入输出接口(Location= 装饰);
//   * 按清单键合并多个阶段变体(vert+frag), 生成 C++ 片段
//     ShaderManifest.generated.inc, 由 ShaderManifest.cpp 包含并填充
//     pictor::mirfak::shaders::ShaderManifest。
//
// 健壮性约定:
//   * 每条指令做 word 边界校验(词计数为 0 或越界即报错退出), 未知指令跳过;
//   * 未知装饰直接跳过; 无法映射的成员类型不进入 Params 并 stderr 告警;
//   * 输出经临时文件 + 内容比对, 内容未变不落盘(避免下游无谓重编)。
//
// 命令行:
//   ShaderReflect --out <输出 .inc 路径>
//                 --manifest <清单键> <spv 路径> [<spv 路径> ...] [--manifest ...]...
//   * 清单键 = ShaderManifest 注册表键(scene_unlit / ui_rect / blit);
//   * 每个 spv 的阶段从二进制自身的 OpEntryPoint ExecutionModel 读取,
//     不信任文件名(文件名仅用于注释与内容哈希标注)。
//
// 清单生成规则(与 ShaderManifest.cpp 手写契约一致, 见其文件头注释):
//   * Params        —— 全部 UBO(StorageClass Uniform, 无 BufferBlock 装饰)结构
//                     成员; 可见阶段 = 成员被 OpAccessChain 使用的阶段(无任何
//                     使用的成员回退为"被声明的阶段", 与手写 CameraPos=Vertex|Pixel
//                     一致)。整数分量向量(ivec*/uvec*)不支持 → 告警跳过;
//   * LayoutEntries —— 仅登记 set0 绑定(rhi::BindGroupLayoutEntry 无 Set 字段,
//                     set≠0 由所属 Pass 直接绑定, 生成文件仅注释记录);
//                     BufferBlock 装饰的 Uniform 结构分类为 StorageBuffer(M1);
//                     同 (set,binding) 的图像 + 采样器合并为 CombinedImageSampler(H10);
//   * PushConstant  —— 大小 = 结构末成员偏移 + 成员大小; 可见阶段 = 声明阶段;
//   * MaterialUboBinding —— set0 且变量名以 "Material" 开头的 UniformBuffer 的
//                     binding(H9 契约), 无则保持哨兵 ~0u。

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

// ============================================================================
// SPIR-V 基础常量(操作码 / 存储类 / 装饰 / 执行模型)
// ============================================================================

enum Op : uint16_t {
    OpNop                  = 0,
    OpName                 = 5,
    OpMemberName           = 6,
    OpEntryPoint           = 15,
    OpTypeVoid             = 19,
    OpTypeBool             = 20,
    OpTypeInt              = 21,
    OpTypeFloat            = 22,
    OpTypeVector           = 23,
    OpTypeMatrix           = 24,
    OpTypeImage            = 25,
    OpTypeSampler          = 26,
    OpTypeSampledImage     = 27,
    OpTypeArray            = 28,
    OpTypeRuntimeArray     = 29,
    OpTypeStruct           = 30,
    OpTypePointer          = 32,
    OpConstant             = 43,
    OpSpecConstant         = 50,
    OpVariable             = 59,
    OpAccessChain          = 65,
    OpInBoundsAccessChain  = 70,
    OpDecorate             = 71,
    OpMemberDecorate       = 72,
};

enum StorageClass : uint32_t {
    StorageUniformConstant = 0,
    StorageInput           = 1,
    StorageUniform         = 2,
    StorageOutput          = 3,
    StoragePushConstant    = 9,
    StorageStorageBuffer   = 12,
};

enum Decoration : uint32_t {
    DecoBufferBlock  = 3,     // SPIR-V 1.0 SSBO 标记(StorageClass Uniform + BufferBlock)
    DecoRowMajor      = 4,
    DecoColMajor      = 5,
    DecoArrayStride   = 6,
    DecoMatrixStride  = 7,
    DecoLocation      = 30,
    DecoBinding       = 33,
    DecoDescriptorSet = 34,
    DecoOffset        = 35,
};

enum ExecModel : uint32_t {
    ExecVertex       = 0,
    ExecTessControl  = 1,
    ExecTessEval     = 2,
    ExecGeometry     = 3,
    ExecFragment     = 4,
    ExecGLCompute    = 5,
    ExecTask         = 5267,   // TaskNV / TaskEXT 同值
    ExecMesh         = 5268,   // MeshNV / MeshEXT 同值
    ExecRayGen       = 5313,
    ExecIntersection = 5314,
    ExecAnyHit       = 5315,
    ExecClosestHit   = 5316,
    ExecMiss         = 5317,
    ExecCallable     = 5318,
};

// ============================================================================
// 解析结果的数据结构
// ============================================================================

struct TypeInfo {
    enum class Kind : uint8_t { Unknown, Void, Bool, Int, Float, Vector, Matrix,
                                Image, Sampler, SampledImage, Array, RuntimeArray,
                                Struct, Pointer };
    Kind Kind{Kind::Unknown};
    uint32_t ComponentType{0};  // Int/Float 位宽; Vector/Matrix 分量类型; SampledImage 图像类型
    uint32_t Count{0};          // Vector 分量数 / Matrix 列数 / Array 长度
    uint32_t Signed{0};         // OpTypeInt 有符号标志
    uint32_t Sampled{0};        // OpTypeImage sampled 操作数(0 未知 / 1 采样 / 2 存储)
    uint32_t Dim{0};            // OpTypeImage Dim 操作数(SPIR-V: 1=2D, 2=3D, 3=Cube…)
    uint32_t ArrayStride{0};    // Array 的 ArrayStride 装饰(0 = 无)
    std::vector<uint32_t> Members;        // Struct 成员类型 id
    std::vector<uint32_t> MemberOffsets;  // 与 Members 对齐的 Offset 装饰(0xFFFFFFFF = 无)
    std::vector<uint32_t> MemberStrides;  // 与 Members 对齐的 MatrixStride 装饰(0 = 无)
};

// OpVariable 的绑定/位置装饰(装饰可先于变量出现, 先暂存后合并)。
struct VarDeco {
    std::optional<uint32_t> Set, Binding, Location;
};

struct Variable {
    uint32_t Id{0};
    uint32_t StorageClass{0};
    uint32_t PointeeType{0};    // 指针剥开后的最终指向类型
    std::string Name;
    std::optional<uint32_t> Set, Binding, Location;
};

struct MemberDeco {
    bool HasOffset{false};
    uint32_t Offset{0};
    uint32_t MatrixStride{0};
    bool RowMajor{false};
};

// 单个 SPIR-V 模块(一个阶段变体)的反射结果。
struct Module {
    std::string FileName;
    uint64_t ContentHash{0};                    // FNV-1a 64(注释用, 与 ShaderLibrary 同常数)
    uint32_t ExecModel{0xFFFFFFFFu};
    std::string EntryName;
    std::vector<uint32_t> EntryInterfaces;
    std::unordered_map<uint32_t, std::string> Names;
    std::unordered_map<uint32_t, std::vector<std::string>> MemberNames;  // key = 结构类型 id
    std::unordered_map<uint32_t, TypeInfo> Types;
    std::unordered_map<uint32_t, uint32_t> Constants;                    // id → 整数值
    std::vector<Variable> Variables;
    std::unordered_map<uint32_t, std::vector<MemberDeco>> MemberDecos;   // key = 结构类型 id
    // 修复 M1: 被 BufferBlock 装饰的结构类型 id(SPIR-V 1.0 SSBO 标记;
    // StorageClass Uniform + BufferBlock → 分类 StorageBuffer)。
    std::unordered_map<uint32_t, bool> SsboStructs;
    // 成员使用标记: key = (结构类型 id << 32) | 成员索引。
    std::unordered_map<uint64_t, bool> UsedMembers;
};

// ============================================================================
// FNV-1a 64(与 ShaderLibrary.cpp 的 Fnv1a64 同常数)
// ============================================================================

uint64_t Fnv1a64(std::vector<uint32_t> const& Words) noexcept
{
    uint64_t Hash = 14695981039346656037ull;
    auto const* Bytes = reinterpret_cast<uint8_t const*>(Words.data());
    for (size_t I = 0; I < Words.size() * sizeof(uint32_t); ++I) {
        Hash = (Hash ^ Bytes[I]) * 1099511628211ull;
    }
    return Hash;
}

[[noreturn]] void Fail(std::string_view What, std::string_view Path = {})
{
    if (Path.empty()) {
        std::fprintf(stderr, "[ShaderReflect] 错误: %.*s\n",
                     static_cast<int>(What.size()), What.data());
    } else {
        std::fprintf(stderr, "[ShaderReflect] 错误: %.*s (%s)\n",
                     static_cast<int>(What.size()), What.data(),
                     std::string(Path).c_str());
    }
    std::exit(1);
}

// ============================================================================
// SPIR-V 模块解析
// ============================================================================

std::vector<uint32_t> ReadSpv(std::filesystem::path const& Path)
{
    std::ifstream In(Path, std::ios::binary);
    if (!In) {
        Fail("无法打开 SPIR-V 文件", Path.string());
    }
    In.seekg(0, std::ios::end);
    std::streamoff const Size = In.tellg();
    In.seekg(0, std::ios::beg);
    if (Size < 0 || Size % 4 != 0) {
        Fail("SPIR-V 文件大小不是 4 的倍数", Path.string());
    }
    std::vector<uint32_t> Words(static_cast<size_t>(Size) / 4, 0);
    In.read(reinterpret_cast<char*>(Words.data()), Size);
    if (!In) {
        Fail("SPIR-V 文件读取失败", Path.string());
    }
    if (Words.size() < 5 || Words[0] != 0x07230203u) {
        Fail("不是合法的 SPIR-V 二进制(魔数校验失败)", Path.string());
    }
    if (Words[4] != 0) {
        Fail("SPIR-V 头部保留字非零", Path.string());
    }
    return Words;
}

// 剥开 OpTypePointer 取最终指向类型; 非指针/未知类型原样返回。
uint32_t PointeeOf(Module const& M, uint32_t TypeId)
{
    auto const It = M.Types.find(TypeId);
    if (It == M.Types.end() || It->second.Kind != TypeInfo::Kind::Pointer) {
        return TypeId;
    }
    return PointeeOf(M, It->second.ComponentType);
}

// 读取指令中的字符串操作数(从 word 指针起, NUL 截断; 查找限定在指令剩余
// 字节内 —— 修复 M6: 无界 strlen 会越过指令末尾读内存)。
std::string ReadString(uint32_t const* W, size_t MaxBytes)
{
    if (MaxBytes == 0) {
        Fail("SPIR-V 字符串操作数无剩余字节");
    }
    void const* const Nul = std::memchr(W, 0, MaxBytes);
    if (Nul == nullptr) {
        Fail("SPIR-V 字符串操作数在指令内未以 NUL 结尾(词边界校验风格: 报错退出)");
    }
    size_t const Len = static_cast<size_t>(static_cast<char const*>(Nul)
                                           - reinterpret_cast<char const*>(W));
    return std::string(reinterpret_cast<char const*>(W), Len);
}

Module ParseModule(std::filesystem::path const& Path)
{
    std::vector<uint32_t> const Words = ReadSpv(Path);
    Module M;
    M.FileName = Path.filename().string();
    M.ContentHash = Fnv1a64(Words);

    // 装饰先于 OpVariable 出现(见 DXC 输出的 OpDecorate 顺序), 先暂存。
    std::unordered_map<uint32_t, VarDeco> PendingVarDecos;

    size_t I = 5;   // 跳过 5 个头部 word
    while (I < Words.size()) {
        uint32_t const W0 = Words[I];
        uint16_t const WordCount = static_cast<uint16_t>(W0 >> 16);
        uint16_t const Opcode = static_cast<uint16_t>(W0 & 0xFFFF);
        if (WordCount == 0) {
            Fail("SPIR-V 指令词计数为 0", Path.string());
        }
        if (I + WordCount > Words.size()) {
            Fail("SPIR-V 指令越过文件末尾(词边界校验失败)", Path.string());
        }
        size_t const End = I + WordCount;
        uint32_t const* W = Words.data() + I;

        switch (Opcode) {
        case OpName: {
            if (WordCount < 3) break;
            M.Names[W[1]] = ReadString(W + 2, (WordCount - 2) * 4);
            break;
        }
        case OpMemberName: {
            if (WordCount < 4) break;
            auto& Names = M.MemberNames[W[1]];
            if (W[2] >= Names.size()) Names.resize(static_cast<size_t>(W[2]) + 1);
            Names[W[2]] = ReadString(W + 3, (WordCount - 3) * 4);
            break;
        }
        case OpEntryPoint: {
            if (WordCount < 4) break;
            M.ExecModel = W[1];
            M.EntryName = ReadString(W + 3, (WordCount - 3) * 4);
            // 接口 id 在名字(按 4 字节对齐占 word)之后。
            size_t const NameWords = (M.EntryName.size() + 1 + 3) / 4;
            size_t const First = 3 + NameWords;
            if (First <= WordCount) {
                M.EntryInterfaces.assign(W + First, W + WordCount);
            }
            break;
        }
        case OpTypeVoid:   M.Types[W[1]] = TypeInfo{TypeInfo::Kind::Void}; break;
        case OpTypeBool:   M.Types[W[1]] = TypeInfo{TypeInfo::Kind::Bool}; break;
        case OpTypeInt: {
            if (WordCount < 4) break;
            TypeInfo T; T.Kind = TypeInfo::Kind::Int;
            T.ComponentType = W[2]; T.Signed = W[3];
            M.Types[W[1]] = T;
            break;
        }
        case OpTypeFloat: {
            if (WordCount < 3) break;
            TypeInfo T; T.Kind = TypeInfo::Kind::Float; T.ComponentType = W[2];
            M.Types[W[1]] = T;
            break;
        }
        case OpTypeVector: {
            if (WordCount < 4) break;
            TypeInfo T; T.Kind = TypeInfo::Kind::Vector;
            T.ComponentType = W[2]; T.Count = W[3];
            M.Types[W[1]] = T;
            break;
        }
        case OpTypeMatrix: {
            if (WordCount < 4) break;
            TypeInfo T; T.Kind = TypeInfo::Kind::Matrix;
            T.ComponentType = W[2]; T.Count = W[3];
            M.Types[W[1]] = T;
            break;
        }
        case OpTypeImage: {
            if (WordCount < 9) break;
            TypeInfo T; T.Kind = TypeInfo::Kind::Image;
            // 操作数: ResultType, ResultId, SampledType, Dim, Depth, Arrayed,
            // MS, Sampled, Format → Sampled = W[7](0 未知/1 采样/2 存储)。
            // 修复: 原取 W[6](MS 标志) —— 存储图(RWTexture*)被误分类为
            // SampledImage, IBL compute 布局/绑定组类型错配(生成内容不可见)。
            T.ComponentType = W[2]; T.Sampled = W[7]; T.Dim = W[3];
            M.Types[W[1]] = T;
            break;
        }
        case OpTypeSampler:      M.Types[W[1]] = TypeInfo{TypeInfo::Kind::Sampler}; break;
        case OpTypeSampledImage: {
            if (WordCount < 3) break;
            TypeInfo T; T.Kind = TypeInfo::Kind::SampledImage; T.ComponentType = W[2];
            M.Types[W[1]] = T;
            break;
        }
        case OpTypeArray: {
            if (WordCount < 4) break;
            TypeInfo T; T.Kind = TypeInfo::Kind::Array;
            T.ComponentType = W[2];
            auto const It = M.Constants.find(W[3]);
            T.Count = (It != M.Constants.end()) ? It->second : 1;   // 长度未解析按 1 兜底
            M.Types[W[1]] = T;
            break;
        }
        case OpTypeRuntimeArray: {
            if (WordCount < 3) break;
            TypeInfo T; T.Kind = TypeInfo::Kind::RuntimeArray; T.ComponentType = W[2];
            M.Types[W[1]] = T;
            break;
        }
        case OpTypeStruct: {
            TypeInfo T; T.Kind = TypeInfo::Kind::Struct;
            T.Members.assign(W + 2, W + WordCount);
            T.MemberOffsets.assign(T.Members.size(), 0xFFFFFFFFu);
            T.MemberStrides.assign(T.Members.size(), 0);
            M.Types[W[1]] = std::move(T);
            break;
        }
        case OpTypePointer: {
            if (WordCount < 4) break;
            TypeInfo T; T.Kind = TypeInfo::Kind::Pointer;
            T.ComponentType = W[3];
            M.Types[W[1]] = T;
            break;
        }
        case OpConstant: case OpSpecConstant: {
            if (WordCount < 4) break;
            M.Constants[W[2]] = W[3];
            break;
        }
        case OpVariable: {
            if (WordCount < 4) break;
            Variable V;
            V.Id = W[2];
            V.StorageClass = W[3];
            V.PointeeType = PointeeOf(M, W[1]);
            auto const NameIt = M.Names.find(V.Id);
            if (NameIt != M.Names.end()) V.Name = NameIt->second;
            M.Variables.push_back(std::move(V));
            break;
        }
        case OpAccessChain: case OpInBoundsAccessChain: {
            // 操作数: 结果类型, 结果 id, 基指针, 索引[0..n]。
            // 基指针为 UBO 变量且首索引为常量 → 标记该成员"本阶段被使用"。
            if (WordCount < 4) break;
            uint32_t const Base = W[3];
            uint32_t FirstIndex = 0;
            bool IndexConstant = false;
            if (WordCount >= 5) {
                auto const It = M.Constants.find(W[4]);
                if (It != M.Constants.end()) { FirstIndex = It->second; IndexConstant = true; }
            }
            for (Variable const& Var : M.Variables) {
                if (Var.Id != Base) continue;
                auto const TypeIt = M.Types.find(Var.PointeeType);
                if (TypeIt == M.Types.end() || TypeIt->second.Kind != TypeInfo::Kind::Struct) break;
                uint32_t const MemberCount = static_cast<uint32_t>(TypeIt->second.Members.size());
                if (!IndexConstant) {
                    for (uint32_t K = 0; K < MemberCount; ++K) {
                        M.UsedMembers[(static_cast<uint64_t>(Var.PointeeType) << 32) | K] = true;
                    }
                } else if (FirstIndex < MemberCount) {
                    M.UsedMembers[(static_cast<uint64_t>(Var.PointeeType) << 32) | FirstIndex] = true;
                }
                break;
            }
            break;
        }
        case OpDecorate: {
            if (WordCount < 3) break;
            uint32_t const Target = W[1];
            uint32_t const Deco = W[2];
            switch (Deco) {
            case DecoDescriptorSet:
                if (WordCount >= 4) PendingVarDecos[Target].Set = W[3];
                break;
            case DecoBinding:
                if (WordCount >= 4) PendingVarDecos[Target].Binding = W[3];
                break;
            case DecoLocation:
                if (WordCount >= 4) PendingVarDecos[Target].Location = W[3];
                break;
            case DecoArrayStride:
                if (WordCount >= 4 && M.Types.count(Target) != 0) M.Types[Target].ArrayStride = W[3];
                break;
            case DecoBufferBlock:
                // 修复 M1: BufferBlock 装饰在结构类型上, 标记为 SSBO(见 SsboStructs)。
                M.SsboStructs[Target] = true;
                break;
            default:
                break;   // 未知/无关装饰: 跳过
            }
            break;
        }
        case OpMemberDecorate: {
            if (WordCount < 4) break;
            uint32_t const StructId = W[1];
            uint32_t const Member = W[2];
            uint32_t const Deco = W[3];
            auto& Decos = M.MemberDecos[StructId];
            if (Member >= Decos.size()) Decos.resize(static_cast<size_t>(Member) + 1);
            MemberDeco& D = Decos[Member];
            switch (Deco) {
            case DecoOffset:
                if (WordCount >= 5) { D.HasOffset = true; D.Offset = W[4]; }
                break;
            case DecoMatrixStride:
                if (WordCount >= 5) D.MatrixStride = W[4];
                break;
            case DecoRowMajor: D.RowMajor = true; break;
            case DecoColMajor: D.RowMajor = false; break;
            default: break;
            }
            break;
        }
        default:
            break;   // 未知指令: 按词计数安全跳过
        }

        I = End;
    }

    // 装饰合并: 暂存的 set/binding/location 回填到变量。
    for (Variable& V : M.Variables) {
        auto const It = PendingVarDecos.find(V.Id);
        if (It != PendingVarDecos.end()) {
            V.Set = It->second.Set;
            V.Binding = It->second.Binding;
            V.Location = It->second.Location;
        }
    }

    if (M.ExecModel == 0xFFFFFFFFu) {
        Fail("模块内没有 OpEntryPoint", Path.string());
    }
    return M;
}

// ============================================================================
// 类型大小 / 对齐(std140 语义; 供 push constant 与 UBO 结构大小计算)
// ============================================================================

uint32_t AlignUp(uint32_t Value, uint32_t Align) noexcept
{
    if (Align == 0) return Value;
    return (Value + Align - 1) & ~(Align - 1);
}

// 成员对齐(std140 简化: 标量 4 / vec2 8 / vec3·vec4·矩阵列 16 / 数组元素 16)。
uint32_t AlignOf(Module const& M, uint32_t TypeId)
{
    auto const It = M.Types.find(TypeId);
    if (It == M.Types.end()) return 4;
    TypeInfo const& T = It->second;
    switch (T.Kind) {
    case TypeInfo::Kind::Vector: return (T.Count == 2) ? 8 : 16;
    case TypeInfo::Kind::Matrix: return AlignOf(M, T.ComponentType);
    case TypeInfo::Kind::Array:  return 16;
    case TypeInfo::Kind::Struct: {
        uint32_t A = 4;
        for (uint32_t Member : T.Members) A = std::max(A, AlignOf(M, Member));
        return A;
    }
    default: return 4;
    }
}

// 类型字节大小(矩阵取 MatrixStride×列数; 结构按成员 Offset + 大小求和,
// 无 Offset 装饰时退回求和 + 对齐 —— 仅防御, DXC 输出总有 Offset)。
uint32_t SizeOf(Module const& M, uint32_t TypeId, uint32_t MatrixStride = 0)
{
    auto const It = M.Types.find(TypeId);
    if (It == M.Types.end()) return 0;
    TypeInfo const& T = It->second;
    switch (T.Kind) {
    case TypeInfo::Kind::Bool:
    case TypeInfo::Kind::Int:
    case TypeInfo::Kind::Float:  return 4;
    case TypeInfo::Kind::Vector: return 4 * T.Count;
    case TypeInfo::Kind::Matrix: {
        uint32_t const Stride = (MatrixStride != 0) ? MatrixStride : AlignUp(SizeOf(M, T.ComponentType), 16);
        return Stride * T.Count;
    }
    case TypeInfo::Kind::Array: {
        uint32_t const Elem = SizeOf(M, T.ComponentType);
        uint32_t const Stride = (T.ArrayStride != 0) ? T.ArrayStride : AlignUp(Elem, 16);
        return Stride * T.Count;
    }
    case TypeInfo::Kind::RuntimeArray: return 0;
    case TypeInfo::Kind::Struct: {
        bool AllOffsets = true;
        for (uint32_t Offset : T.MemberOffsets) {
            if (Offset == 0xFFFFFFFFu) { AllOffsets = false; break; }
        }
        uint32_t Size = 0;
        uint32_t Cursor = 0;
        for (size_t I = 0; I < T.Members.size(); ++I) {
            uint32_t const MemberSize = SizeOf(M, T.Members[I], T.MemberStrides[I]);
            if (AllOffsets) {
                Size = std::max(Size, T.MemberOffsets[I] + MemberSize);
            } else {
                Cursor = AlignUp(Cursor, AlignOf(M, T.Members[I]));
                Cursor += MemberSize;
            }
        }
        return AllOffsets ? Size : Cursor;
    }
    default: return 0;
    }
}

// ============================================================================
// 阶段 ↔ rhi 枚举名 / 描述符分类 / 参数类型 映射
// ============================================================================

std::string_view StageEnumName(uint32_t ExecModel)
{
    switch (ExecModel) {
    case ExecVertex:       return "Vertex";
    case ExecFragment:     return "Pixel";
    case ExecGeometry:     return "Geometry";
    case ExecTessControl:  return "TessControl";
    case ExecTessEval:     return "TessEvaluation";
    case ExecGLCompute:    return "Compute";
    case ExecMesh:         return "Mesh";
    case ExecTask:         return "Task";
    case ExecRayGen:       return "RayGeneration";
    case ExecAnyHit:       return "AnyHit";
    case ExecClosestHit:   return "ClosestHit";
    case ExecMiss:         return "Miss";
    case ExecIntersection: return "Intersection";
    case ExecCallable:     return "Callable";
    default:               return {};
    }
}

std::string_view StageDisplayName(uint32_t ExecModel)
{
    switch (ExecModel) {
    case ExecVertex:       return "Vertex";
    case ExecFragment:     return "Fragment";
    case ExecGeometry:     return "Geometry";
    case ExecTessControl:  return "TessControl";
    case ExecTessEval:     return "TessEvaluation";
    case ExecGLCompute:    return "Compute";
    case ExecMesh:         return "Mesh";
    case ExecTask:         return "Task";
    case ExecRayGen:       return "RayGen";
    case ExecAnyHit:       return "AnyHit";
    case ExecClosestHit:   return "ClosestHit";
    case ExecMiss:         return "Miss";
    case ExecIntersection: return "Intersection";
    case ExecCallable:     return "Callable";
    default:               return "Unknown";
    }
}

// 阶段掩码位(与 rhi::EShaderStage_t 的位定义一致, 见 Rhi.hpp)。
uint32_t StageBit(uint32_t ExecModel)
{
    switch (ExecModel) {
    case ExecVertex:       return 1u << 0;
    case ExecFragment:     return 1u << 1;
    case ExecGeometry:     return 1u << 2;
    case ExecTessControl:  return 1u << 3;
    case ExecTessEval:     return 1u << 4;
    case ExecGLCompute:    return 1u << 5;
    case ExecMesh:         return 1u << 6;
    case ExecTask:         return 1u << 7;
    case ExecRayGen:       return 1u << 8;
    case ExecAnyHit:       return 1u << 9;
    case ExecClosestHit:   return 1u << 10;
    case ExecMiss:         return 1u << 11;
    case ExecIntersection: return 1u << 12;
    case ExecCallable:     return 1u << 13;
    default:               return 0;
    }
}

// 掩码 → 生成代码表达式(按 Rhi.hpp 枚举序展开; 0 → rhi::EShaderStage{})。
std::string StageMaskExpr(uint32_t Mask)
{
    static constexpr uint32_t Ordered[] = {
        1u << 0, 1u << 1, 1u << 2, 1u << 3, 1u << 4, 1u << 5, 1u << 6, 1u << 7,
        1u << 8, 1u << 9, 1u << 10, 1u << 11, 1u << 12, 1u << 13,
    };
    static constexpr char const* Names[] = {
        "Vertex", "Pixel", "Geometry", "TessControl", "TessEvaluation", "Compute",
        "Mesh", "Task", "RayGeneration", "AnyHit", "ClosestHit", "Miss",
        "Intersection", "Callable",
    };
    std::string Out;
    for (size_t I = 0; I < 14; ++I) {
        if ((Mask & Ordered[I]) == 0) continue;
        if (Out.empty()) {
            Out = std::string("rhi::EShaderStage(rhi::EShaderStage_t::") + Names[I] + ")";
        } else {
            Out += " | rhi::EShaderStage_t::" + std::string(Names[I]);
        }
    }
    return Out.empty() ? std::string("rhi::EShaderStage{}") : Out;
}

// 掩码 → 注释用可见阶段文本("Vertex|Pixel"; 0 → "-")。
std::string StageMaskComment(uint32_t Mask)
{
    static constexpr uint32_t Ordered[] = {
        1u << 0, 1u << 1, 1u << 2, 1u << 3, 1u << 4, 1u << 5, 1u << 6, 1u << 7,
        1u << 8, 1u << 9, 1u << 10, 1u << 11, 1u << 12, 1u << 13,
    };
    static constexpr char const* Names[] = {
        "Vertex", "Pixel", "Geometry", "TessControl", "TessEvaluation", "Compute",
        "Mesh", "Task", "RayGeneration", "AnyHit", "ClosestHit", "Miss",
        "Intersection", "Callable",
    };
    std::string Out;
    for (size_t I = 0; I < 14; ++I) {
        if ((Mask & Ordered[I]) == 0) continue;
        if (!Out.empty()) Out += "|";
        Out += Names[I];
    }
    return Out.empty() ? std::string("-") : Out;
}

// 清单键 → 生成函数后缀("scene_unlit" → "SceneUnlit"; "ui" 词为缩写,
// 全大写 → "ui_rect" → "UIRect", 与仓库 UI 前缀统一大写约定一致)。
std::string PascalCase(std::string_view Key)
{
    std::string Out;
    bool Upper = true;
    for (size_t Pos = 0; Pos < Key.size(); ++Pos) {
        char const C = Key[Pos];
        if (C == '_' || C == '-' || C == '.') { Upper = true; continue; }
        // 独立的 "ui" 词作为缩写全大写(与仓库 UI 前缀统一大写约定一致)。
        if (Upper && C == 'u' && Pos + 1 < Key.size() && Key[Pos + 1] == 'i' &&
            (Pos + 2 >= Key.size() || Key[Pos + 2] == '_' || Key[Pos + 2] == '-' ||
             Key[Pos + 2] == '.')) {
            Out += "UI";
            ++Pos;   // 跳过 'i'
            continue;
        }
        Out += Upper ? static_cast<char>(std::toupper(static_cast<unsigned char>(C)))
                     : static_cast<char>(C);
        Upper = false;
    }
    return Out;
}

std::string Quote(std::string_view S)
{
    std::string Out{"\""};
    for (char C : S) {
        if (C == '"' || C == '\\') Out += '\\';
        Out += C;
    }
    Out += '"';
    return Out;
}

// UBO/SSBO 成员类型 → EParamType::Xxx(不可映射返回空, 调用方跳过并告警)。
std::string ParamTypeName(Module const& M, uint32_t TypeId, std::string_view FileName)
{
    auto const It = M.Types.find(TypeId);
    if (It == M.Types.end()) return {};
    TypeInfo const& T = It->second;
    switch (T.Kind) {
    case TypeInfo::Kind::Float: return (T.ComponentType == 32) ? "EParamType::Float" : "";
    case TypeInfo::Kind::Int:   return T.Signed ? "EParamType::Int" : "EParamType::UInt";
    case TypeInfo::Kind::Bool:  return "EParamType::Bool";
    case TypeInfo::Kind::Vector: {
        // 修复 L1: 整数分量向量(ivec2/3/4、uvec*)没有 EParamType 对应枚举,
        // 此前误映射为 Vec2/3/4(材质按浮点布局解释整数位模式)—— 告警并跳过,
        // 不进入 Params。
        auto const CompIt = M.Types.find(T.ComponentType);
        if (CompIt != M.Types.end() && CompIt->second.Kind == TypeInfo::Kind::Int) {
            std::fprintf(stderr,
                         "[ShaderReflect] 警告: %.*s 存在整数分量向量成员, EParamType 不支持, "
                         "该参数不进入 Params\n",
                         static_cast<int>(FileName.size()), FileName.data());
            return {};
        }
        switch (T.Count) {
        case 2: return "EParamType::Vec2";
        case 3: return "EParamType::Vec3";
        case 4: return "EParamType::Vec4";
        default: return {};
        }
    }
    case TypeInfo::Kind::Matrix:
        if (T.Count == 4) return "EParamType::Mat4";
        // mat2/mat3: EParamType 无对应枚举, 按 Mat4 兜底(与材质系统 v1 约定一致)。
        if (T.Count == 2 || T.Count == 3) {
            std::fprintf(stderr, "[ShaderReflect] 警告: %.*s 存在 mat%d 成员, 按 EParamType::Mat4 兜底映射\n",
                         static_cast<int>(FileName.size()), FileName.data(), T.Count);
            return "EParamType::Mat4";
        }
        return {};
    default:
        std::fprintf(stderr, "[ShaderReflect] 警告: %.*s 存在不可映射的 UBO 成员类型, 该参数不进入 Params\n",
                     static_cast<int>(FileName.size()), FileName.data());
        return {};
    }
}

// ============================================================================
// 反射汇总与 .inc 生成
// ============================================================================

// 一个阶段内的绑定反射。
struct StageBinding {
    uint32_t Set{0}, Binding{0}, ArrayCount{1};
    std::string KindComment;            // 注释用分类名
    std::string RhiType;                // rhi::EDescriptorType::Xxx
    std::string VarName, TypeName;      // 变量名 / UBO 类型名(可空)
    std::vector<std::string> MemberNames;
    std::vector<uint32_t> MemberOffsets, MemberSizes;
    std::vector<std::string> MemberTypes;   // EParamType::Xxx(空 = 不可映射)
    std::vector<bool> MemberUsed;
    uint32_t StructId{0};
    uint32_t ImageDim{0};               // H10-1: SampledImage 的图像维度(1=2D, 3=Cube)
};

// 反射单个模块的资源绑定(UBO / UniformConstant / SSBO; push constant 单独处理)。
std::vector<StageBinding> ReflectBindings(Module const& M)
{
    std::vector<StageBinding> Out;
    for (Variable const& V : M.Variables) {
        if (V.StorageClass != StorageUniform && V.StorageClass != StorageUniformConstant
            && V.StorageClass != StorageStorageBuffer) {
            continue;
        }
        StageBinding B;
        B.Set = V.Set.value_or(0);
        B.Binding = V.Binding.value_or(0);
        B.VarName = V.Name;
        uint32_t Pointee = V.PointeeType;   // 数组时取下层元素类型
        auto const TypeIt = M.Types.find(Pointee);
        TypeInfo const* T = (TypeIt != M.Types.end()) ? &TypeIt->second : nullptr;

        if (V.StorageClass == StorageUniform || V.StorageClass == StorageStorageBuffer) {
            if (T && T->Kind == TypeInfo::Kind::Array) {
                B.ArrayCount = T->Count;
                Pointee = T->ComponentType;
                T = (M.Types.count(Pointee) != 0) ? &M.Types.at(Pointee) : nullptr;
            }
            // 修复 M1: SPIR-V 1.0 的 StructuredBuffer/RWStructuredBuffer 用
            // StorageClass Uniform + BufferBlock 装饰表示 —— 按 BufferBlock
            // 分类为 StorageBuffer, 不再一律标 UniformBuffer。(数组剥壳后判定,
            // BufferBlock 装饰在最终结构类型上。)
            bool const IsSsbo = (V.StorageClass == StorageStorageBuffer)
                || (T && T->Kind == TypeInfo::Kind::Struct
                    && M.SsboStructs.count(Pointee) != 0);
            B.RhiType = IsSsbo ? "rhi::EDescriptorType::StorageBuffer"
                               : "rhi::EDescriptorType::UniformBuffer";
            B.KindComment = IsSsbo ? "StorageBuffer" : "UniformBuffer";
            if (!T || T->Kind != TypeInfo::Kind::Struct) {
                std::fprintf(stderr, "[ShaderReflect] 警告: %s 的 UBO/SSBO 变量指向非结构类型, 按空处理\n",
                             M.FileName.c_str());
                Out.push_back(std::move(B));
                continue;
            }
        } else {   // UniformConstant
            if (!T) {
                std::fprintf(stderr, "[ShaderReflect] 警告: %s 的 UniformConstant 变量类型缺失, 跳过\n",
                             M.FileName.c_str());
                continue;
            }
            if (T->Kind == TypeInfo::Kind::SampledImage) {
                B.RhiType = "rhi::EDescriptorType::CombinedImageSampler";
                B.KindComment = "CombinedImageSampler";
                // H10-1: 记录图像维度(经图像类型 id 反查), 供清单纹理参数
                // 类型(Texture2D/TextureCube)生成。
                auto const ImgIt = M.Types.find(T->ComponentType);
                if (ImgIt != M.Types.end()) {
                    B.ImageDim = ImgIt->second.Dim;
                }
            } else if (T->Kind == TypeInfo::Kind::Image) {
                B.RhiType = (T->Sampled == 2) ? "rhi::EDescriptorType::StorageImage"
                                              : "rhi::EDescriptorType::SampledImage";
                B.KindComment = (T->Sampled == 2) ? "StorageImage" : "SampledImage";
            } else if (T->Kind == TypeInfo::Kind::Sampler) {
                B.RhiType = "rhi::EDescriptorType::Sampler";
                B.KindComment = "Sampler";
            } else {
                std::fprintf(stderr, "[ShaderReflect] 警告: %s 的 UniformConstant 类型不受支持, 跳过\n",
                             M.FileName.c_str());
                continue;
            }
            Out.push_back(std::move(B));
            continue;
        }

        // UBO/SSBO 结构: 解析成员(名字/偏移/大小/类型/使用情况)。
        B.StructId = Pointee;
        auto const NameIt = M.Names.find(Pointee);
        B.TypeName = (NameIt != M.Names.end()) ? NameIt->second : std::string{};
        auto const MemberNameIt = M.MemberNames.find(Pointee);
        auto const DecoIt = M.MemberDecos.find(Pointee);
        for (size_t K = 0; K < T->Members.size(); ++K) {
            std::string Name;
            if (MemberNameIt != M.MemberNames.end() && K < MemberNameIt->second.size()) {
                Name = MemberNameIt->second[K];
            } else {
                Name = "member" + std::to_string(K);
            }
            uint32_t Offset = 0;
            uint32_t Stride = 0;
            if (DecoIt != M.MemberDecos.end() && K < DecoIt->second.size()) {
                if (DecoIt->second[K].HasOffset) Offset = DecoIt->second[K].Offset;
                Stride = DecoIt->second[K].MatrixStride;
            }
            B.MemberNames.push_back(std::move(Name));
            B.MemberOffsets.push_back(Offset);
            B.MemberSizes.push_back(SizeOf(M, T->Members[K], Stride));
            B.MemberTypes.push_back(ParamTypeName(M, T->Members[K], M.FileName));
            B.MemberUsed.push_back(M.UsedMembers.count((static_cast<uint64_t>(Pointee) << 32) | static_cast<uint32_t>(K)) != 0);
        }
        Out.push_back(std::move(B));
    }
    std::sort(Out.begin(), Out.end(), [](StageBinding const& A, StageBinding const& B) {
        return (A.Set != B.Set) ? A.Set < B.Set : A.Binding < B.Binding;
    });
    return Out;
}

// push constant 反射(大小 + 成员偏移 + 声明阶段)。
struct PushInfo {
    bool Present{false};
    uint32_t Size{0};
    std::string TypeName;
    std::vector<std::string> MemberDescs;   // "名字@偏移(大小B)"
};

PushInfo ReflectPush(Module const& M)
{
    PushInfo P;
    for (Variable const& V : M.Variables) {
        if (V.StorageClass != StoragePushConstant) continue;
        auto const TypeIt = M.Types.find(V.PointeeType);
        if (TypeIt == M.Types.end() || TypeIt->second.Kind != TypeInfo::Kind::Struct) {
            std::fprintf(stderr, "[ShaderReflect] 警告: %s 的 PushConstant 变量指向非结构类型, 忽略\n",
                         M.FileName.c_str());
            continue;
        }
        TypeInfo const& T = TypeIt->second;
        P.Present = true;
        P.Size = std::max(P.Size, SizeOf(M, V.PointeeType));
        auto const NameIt = M.Names.find(V.PointeeType);
        P.TypeName = (NameIt != M.Names.end()) ? NameIt->second : std::string{};
        auto const MemberNameIt = M.MemberNames.find(V.PointeeType);
        auto const DecoIt = M.MemberDecos.find(V.PointeeType);
        for (size_t K = 0; K < T.Members.size(); ++K) {
            std::string Name;
            if (MemberNameIt != M.MemberNames.end() && K < MemberNameIt->second.size()) {
                Name = MemberNameIt->second[K];
            } else {
                Name = "member" + std::to_string(K);
            }
            uint32_t Offset = 0;
            uint32_t Stride = 0;
            if (DecoIt != M.MemberDecos.end() && K < DecoIt->second.size()) {
                if (DecoIt->second[K].HasOffset) Offset = DecoIt->second[K].Offset;
                Stride = DecoIt->second[K].MatrixStride;
            }
            P.MemberDescs.push_back(Name + "@" + std::to_string(Offset) + "("
                                    + std::to_string(SizeOf(M, T.Members[K], Stride)) + "B)");
        }
        break;   // 一个模块至多一个 push constant 块
    }
    return P;
}

// 跨阶段合并的参数行。
struct GroupParam {
    std::string Name;
    std::string TypeName;   // 空 = 不可映射(不进 Params)
    uint32_t Offset{0}, Size{0}, Set{0}, Binding{0};
    uint32_t UsageMask{0}, DeclaredMask{0};
};

// 跨阶段合并的绑定行。
struct GroupBinding {
    uint32_t Set{0}, Binding{0}, ArrayCount{1};
    uint32_t StageMask{0};
    std::string KindComment, RhiType, VarName, TypeName;
    std::vector<GroupParam> Params;
    uint32_t StructSize{0};
    uint32_t ImageDim{0};   // H10-1: CIS 绑定的图像维度(跨阶段合并取首个非零)
};

struct GroupPush {
    uint32_t Size{0}, StageMask{0};
    std::string TypeName;
    std::vector<std::string> MemberDescs;
};

// 一个清单键(多阶段变体)的合并结果。
struct GroupResult {
    std::string Key;
    std::vector<Module> Stages;      // 参与合并的模块(命令行顺序)
    std::vector<GroupBinding> Bindings;
    std::vector<GroupParam> Params;
    GroupPush Push;
    uint32_t IoStageMask{0};
};

GroupResult MergeGroup(std::string Key, std::vector<Module> Stages)
{
    GroupResult G;
    G.Key = std::move(Key);
    G.Stages = std::move(Stages);

    // 每阶段反射 → 按 (set, binding) 合并。
    std::unordered_map<uint64_t, size_t> BindingIndex;
    for (Module const& M : G.Stages) {
        uint32_t const Bit = StageBit(M.ExecModel);
        if (Bit == 0) {
            Fail("不支持的执行模型", M.FileName);
        }
        G.IoStageMask |= Bit;

        // push constant 合并(大小取最大, 阶段取并集)。
        PushInfo P = ReflectPush(M);
        if (P.Present) {
            G.Push.Size = std::max(G.Push.Size, P.Size);
            G.Push.StageMask |= Bit;
            if (G.Push.TypeName.empty()) G.Push.TypeName = P.TypeName;
            if (G.Push.MemberDescs.empty()) G.Push.MemberDescs = std::move(P.MemberDescs);
        }

        for (StageBinding& B : ReflectBindings(M)) {
            uint64_t const Key2 = (static_cast<uint64_t>(B.Set) << 32) | B.Binding;
            auto const It = BindingIndex.find(Key2);
            if (It == BindingIndex.end()) {
                BindingIndex[Key2] = G.Bindings.size();
                GroupBinding GB;
                GB.Set = B.Set;
                GB.Binding = B.Binding;
                GB.ArrayCount = B.ArrayCount;
                GB.KindComment = std::move(B.KindComment);
                GB.RhiType = std::move(B.RhiType);
                GB.VarName = std::move(B.VarName);
                GB.TypeName = std::move(B.TypeName);
                GB.StructSize = (B.StructId != 0) ? SizeOf(M, B.StructId) : 0;
                G.Bindings.push_back(std::move(GB));
            }
            GroupBinding& GB = G.Bindings[BindingIndex[Key2]];
            GB.StageMask |= Bit;
            GB.ArrayCount = std::max(GB.ArrayCount, B.ArrayCount);
            if (GB.TypeName.empty()) GB.TypeName = B.TypeName;
            if (GB.VarName.empty()) GB.VarName = B.VarName;
            if (GB.ImageDim == 0) GB.ImageDim = B.ImageDim;   // H10-1
            // 修复 H10: 同 (set,binding) 下 OpTypeImage(非存储图像)与
            // OpTypeSampler 并存(HLSL Texture2D + SamplerComparisonState 同槽,
            // 或跨阶段图像/采样器同槽)→ 运行时布局为 CombinedImageSampler。
            // 此前取首现条目(图像)误分类为 SampledImage, 与 rhi 实际绑定
            // (CombinedImageSampler) 不符。
            {
                auto const& IsImageLike = [](std::string const& Kind) {
                    return Kind == "SampledImage" || Kind == "Sampler";
                };
                if (GB.KindComment != B.KindComment
                    && ((IsImageLike(GB.KindComment) && IsImageLike(B.KindComment))
                        || GB.KindComment == "CombinedImageSampler"
                        || B.KindComment == "CombinedImageSampler")) {
                    GB.KindComment = "CombinedImageSampler";
                    GB.RhiType = "rhi::EDescriptorType::CombinedImageSampler";
                }
            }
            // 成员按名合并(保持首现顺序)。
            for (size_t K = 0; K < B.MemberNames.size(); ++K) {
                auto It2 = std::find_if(GB.Params.begin(), GB.Params.end(),
                                        [&](GroupParam const& P) { return P.Name == B.MemberNames[K]; });
                if (It2 == GB.Params.end()) {
                    GroupParam GP;
                    GP.Name = B.MemberNames[K];
                    GP.TypeName = B.MemberTypes[K];
                    GP.Offset = B.MemberOffsets[K];
                    GP.Size = B.MemberSizes[K];
                    GP.Set = B.Set;
                    GP.Binding = B.Binding;
                    GB.Params.push_back(std::move(GP));
                    It2 = std::prev(GB.Params.end());
                } else if (It2->Offset != B.MemberOffsets[K] || It2->Size != B.MemberSizes[K]) {
                    std::fprintf(stderr,
                                 "[ShaderReflect] 警告: %s 的成员 '%s' 跨阶段偏移/大小不一致"
                                 "(保留首个阶段的 %u/%u, 现为 %u/%u)\n",
                                 G.Key.c_str(), It2->Name.c_str(), It2->Offset, It2->Size,
                                 B.MemberOffsets[K], B.MemberSizes[K]);
                }
                // 成员跨阶段使用/声明标记。
                if (B.MemberUsed[K]) It2->UsageMask |= Bit;
                It2->DeclaredMask |= Bit;
            }
        }
    }

    std::sort(G.Bindings.begin(), G.Bindings.end(), [](GroupBinding const& A, GroupBinding const& B) {
        return (A.Set != B.Set) ? A.Set < B.Set : A.Binding < B.Binding;
    });

    // Params = 全部 UBO 成员, 顺序 = 绑定序 + 成员序; 可见阶段 = 使用阶段,
    // 无任何使用的成员回退为声明阶段(与手写 CameraPos 语义一致)。
    // H10-1: 无成员的 CIS 绑定(纹理/采样器)以变量名登记为纹理参数 —— 材质
    // 系统据此按名校验模板参数并写入绑定组(此前清单只有 UBO 成员, 材质
    // 纹理槽无法经清单校验/绑定)。
    for (GroupBinding const& GB : G.Bindings) {
        for (GroupParam const& GP : GB.Params) {
            if (!GP.TypeName.empty()) {
                GroupParam P = GP;
                P.UsageMask = GP.UsageMask;
                P.DeclaredMask = GP.DeclaredMask;
                G.Params.push_back(std::move(P));
            }
        }
        if (GB.Params.empty() && GB.KindComment == "CombinedImageSampler"
            && !GB.VarName.empty()) {
            GroupParam P;
            P.Name = GB.VarName;
            // SPIR-V Dim: 1 = 2D, 3 = Cube(其余维度材质系统无对应枚举,
            // 回退 Texture2D; 场景绑定不按名查参数, 无消费方影响)。
            P.TypeName = (GB.ImageDim == 3) ? "EParamType::TextureCube"
                                            : "EParamType::Texture2D";
            P.Offset = 0;
            P.Size = 0;
            P.Set = GB.Set;
            P.Binding = GB.Binding;
            P.UsageMask = GB.StageMask;
            P.DeclaredMask = GB.StageMask;
            G.Params.push_back(std::move(P));
        }
    }
    return G;
}

// 入口点/接口注释: "Vertex \"main\"(file); ..."。
std::string EntryPointComment(GroupResult const& G)
{
    std::string Out;
    for (Module const& M : G.Stages) {
        if (!Out.empty()) Out += "; ";
        Out += StageDisplayName(M.ExecModel);
        Out += " \"";
        Out += M.EntryName;
        Out += "\"(" + M.FileName + ")";
    }
    return Out;
}

// 接口(Input/Output + Location)注释。
std::string InterfaceComment(GroupResult const& G)
{
    std::string Out;
    for (Module const& M : G.Stages) {
        // 收集入口点接口变量 id → 变量。
        std::unordered_map<uint32_t, Variable const*> ById;
        for (Variable const& V : M.Variables) ById[V.Id] = &V;
        std::vector<std::string> Ins, Outs;
        for (uint32_t Id : M.EntryInterfaces) {
            auto const It = ById.find(Id);
            if (It == ById.end()) continue;
            Variable const& V = *It->second;
            std::string Text = V.Name.empty() ? ("%_" + std::to_string(V.Id)) : V.Name;
            if (V.Location) Text += " @Location" + std::to_string(*V.Location);
            if (V.StorageClass == StorageInput) Ins.push_back(std::move(Text));
            else if (V.StorageClass == StorageOutput) Outs.push_back(std::move(Text));
        }
        if (Ins.empty() && Outs.empty()) continue;
        if (!Out.empty()) Out += "\n//   ";
        Out += "[" + M.FileName + "] 输入: ";
        for (size_t K = 0; K < Ins.size(); ++K) Out += (K ? ", " : "") + Ins[K];
        Out += "; 输出: ";
        for (size_t K = 0; K < Outs.size(); ++K) Out += (K ? ", " : "") + Outs[K];
    }
    return Out;
}

void EmitGroup(std::string& Text, GroupResult const& G)
{
    Text += "\n// ---------------------------------------------------------------------------\n";
    Text += "// " + G.Key + " — 反射自: ";
    for (size_t K = 0; K < G.Stages.size(); ++K) {
        char Buf[48];
        std::snprintf(Buf, sizeof(Buf), "0x%016llX", static_cast<unsigned long long>(G.Stages[K].ContentHash));
        Text += (K ? ", " : "") + G.Stages[K].FileName + "(FNV-1a64 " + Buf + ")";
    }
    Text += "\n";
    Text += "// 入口点: " + EntryPointComment(G) + "\n";
    std::string const Io = InterfaceComment(G);
    if (!Io.empty()) Text += "// 接口: " + Io + "\n";
    Text += "// 描述符绑定(反射全集; 仅 set0 进入 LayoutEntries, set≠0 由所属 Pass 直接绑定):\n";
    for (GroupBinding const& GB : G.Bindings) {
        Text += "//   set" + std::to_string(GB.Set) + "/binding" + std::to_string(GB.Binding)
             + " " + GB.KindComment + ", ArrayCount=" + std::to_string(GB.ArrayCount)
             + ", 可见 " + StageMaskComment(GB.StageMask);
        if (!GB.VarName.empty()) {
            Text += " (" + GB.VarName;
            if (!GB.TypeName.empty()) Text += " → " + GB.TypeName;
            if (GB.StructSize != 0) Text += ", " + std::to_string(GB.StructSize) + "B";
            Text += ")";
        }
        Text += "\n";
        if (!GB.Params.empty()) {
            Text += "//     成员: ";
            for (size_t K = 0; K < GB.Params.size(); ++K) {
                GroupParam const& GP = GB.Params[K];
                Text += (K ? ", " : "") + GP.Name + "@" + std::to_string(GP.Offset)
                     + "(" + std::to_string(GP.Size) + "B)";
            }
            Text += "\n";
        }
    }
    if (G.Push.Size != 0) {
        Text += "// push constant: " + (G.Push.TypeName.empty() ? std::string("(未命名)") : G.Push.TypeName)
             + ", " + std::to_string(G.Push.Size) + "B, 可见 " + StageMaskComment(G.Push.StageMask);
        if (!G.Push.MemberDescs.empty()) {
            Text += " {";
            for (size_t K = 0; K < G.Push.MemberDescs.size(); ++K) {
                Text += (K ? ", " : "") + G.Push.MemberDescs[K];
            }
            Text += "}";
        }
        Text += "\n";
    } else {
        Text += "// push constant: 无\n";
    }

    std::string const Fn = "Generated" + PascalCase(G.Key) + "Manifest";
    Text += "ShaderManifest " + Fn + "()\n{\n";
    Text += "    ShaderManifest M;\n";
    if (!G.Params.empty()) {
        Text += "    M.Params = {\n";
        for (GroupParam const& GP : G.Params) {
            uint32_t const Mask = GP.UsageMask != 0 ? GP.UsageMask : GP.DeclaredMask;
            Text += "        { " + Quote(GP.Name) + ", " + GP.TypeName + ", "
                 + std::to_string(GP.Offset) + ", " + std::to_string(GP.Size) + ", "
                 + std::to_string(GP.Set) + ", " + std::to_string(GP.Binding) + ", "
                 + StageMaskExpr(Mask) + " },\n";
        }
        Text += "    };\n";
    } else {
        Text += "    // M.Params 为空(该着色器无 UBO 成员参数)。\n";
    }
    // LayoutEntries: 仅 set0。
    std::vector<GroupBinding const*> Set0;
    for (GroupBinding const& GB : G.Bindings) {
        if (GB.Set == 0) Set0.push_back(&GB);
    }
    if (!Set0.empty()) {
        Text += "    M.LayoutEntries = {\n";
        for (GroupBinding const* GB : Set0) {
            Text += "        { " + std::to_string(GB->Binding) + ", " + GB->RhiType + ", "
                 + std::to_string(GB->ArrayCount) + ", " + StageMaskExpr(GB->StageMask) + " },\n";
        }
        Text += "    };\n";
    } else {
        Text += "    // M.LayoutEntries 为空(该着色器无 set0 绑定)。\n";
    }
    // 材质专用 UBO(H9/v2): 任意 set 中 UBO 变量名以 "Material" 开头的
    // UniformBuffer 记入 MaterialSet/MaterialUboBinding(命名约定, 与
    // MaterialBinder 契约一致); 无 → 保持默认哨兵 ~0u, bind() 据此中止
    // 实例 UBO 绑定。材质集合(该 set)的全部布局条目记入 MaterialLayoutEntries,
    // 供场景管线固定集合布局与 MaterialBinder 布局/绑定组构建共用。
    uint32_t MaterialUboBinding = ~0u;
    uint32_t MaterialSet = ~0u;
    for (GroupBinding const& GB : G.Bindings) {
        if (GB.RhiType == "rhi::EDescriptorType::UniformBuffer"
            && GB.VarName.rfind("Material", 0) == 0) {
            MaterialUboBinding = GB.Binding;
            MaterialSet = GB.Set;
            break;
        }
    }
    if (MaterialSet != ~0u) {
        Text += "    M.MaterialUboBinding = " + std::to_string(MaterialUboBinding) + ";\n";
        Text += "    M.MaterialSet = " + std::to_string(MaterialSet) + ";\n";
        std::vector<GroupBinding const*> MaterialEntries;
        for (GroupBinding const& GB : G.Bindings) {
            if (GB.Set == MaterialSet) MaterialEntries.push_back(&GB);
        }
        if (!MaterialEntries.empty()) {
            Text += "    M.MaterialLayoutEntries = {\n";
            for (GroupBinding const* GB : MaterialEntries) {
                Text += "        { " + std::to_string(GB->Binding) + ", " + GB->RhiType + ", "
                     + std::to_string(GB->ArrayCount) + ", " + StageMaskExpr(GB->StageMask) + " },\n";
            }
            Text += "    };\n";
        }
    } else {
        Text += "    // M.MaterialUboBinding = ~0u(无材质专用 UBO)。\n";
    }
    if (G.Push.Size != 0) {
        Text += "    M.PushConstantSize   = " + std::to_string(G.Push.Size) + ";\n";
        Text += "    M.PushConstantStages = " + StageMaskExpr(G.Push.StageMask) + ";\n";
    } else {
        Text += "    // M.PushConstantSize = 0(该着色器无 push constant)。\n";
    }
    Text += "    return M;\n}\n";
}

// 写文件: 先写临时文件, 内容与现文件一致则不落盘(避免下游无谓重编)。
void WriteIfChanged(std::filesystem::path const& Out, std::string const& Text)
{
    std::filesystem::path const Tmp = Out.string() + ".tmp";
    {
        std::ofstream F(Tmp, std::ios::binary | std::ios::trunc);
        if (!F) {
            Fail("无法写入临时输出文件", Tmp.string());
        }
        F.write(Text.data(), static_cast<std::streamsize>(Text.size()));
        if (!F) {
            Fail("输出写入失败", Tmp.string());
        }
    }
    std::error_code Ec;
    if (std::filesystem::exists(Out, Ec)) {
        std::ifstream A(Out, std::ios::binary);
        std::ifstream B(Tmp, std::ios::binary);
        bool Same = A.good() && B.good();
        if (Same) {
            std::string SA((std::istreambuf_iterator<char>(A)), {});
            std::string SB((std::istreambuf_iterator<char>(B)), {});
            Same = (SA == SB);
        }
        if (Same) {
            std::filesystem::remove(Tmp, Ec);
            return;   // 内容一致: 不更新目标文件时间戳
        }
        std::filesystem::remove(Out, Ec);
    }
    std::filesystem::rename(Tmp, Out, Ec);
    if (Ec) {
        Fail("输出文件替换失败", Out.string());
    }
}

} // namespace

int main(int argc, char** argv)
{
    std::string OutPath;
    std::vector<std::pair<std::string, std::vector<std::string>>> Groups;   // {清单键, spv 路径}
    for (int I = 1; I < argc; ++I) {
        std::string_view const Arg = argv[I];
        if (Arg == "--out") {
            if (I + 1 >= argc) Fail("--out 缺少路径参数");
            OutPath = argv[++I];
        } else if (Arg == "--manifest") {
            if (I + 1 >= argc) Fail("--manifest 缺少清单键");
            std::string Key = argv[++I];
            std::vector<std::string> Paths;
            while (I + 1 < argc && std::string_view(argv[I + 1]) != "--manifest"
                   && std::string_view(argv[I + 1]) != "--out") {
                Paths.emplace_back(argv[++I]);
            }
            if (Paths.empty()) Fail("--manifest 缺少 spv 输入", Key);
            Groups.emplace_back(std::move(Key), std::move(Paths));
        } else {
            Fail("未知参数", Arg);
        }
    }
    if (OutPath.empty()) Fail("缺少 --out 输出路径");
    if (Groups.empty()) Fail("缺少 --manifest 输入分组");

    // 解析 + 合并 + 生成。
    std::string Text;
    Text += "// ============================================================================\n";
    Text += "// ShaderManifest.generated.inc — 构建期 ShaderReflect 生成; 手工修改会被覆盖!\n";
    Text += "// 源: src/mirfak/shaders/hlsl/*.hlsl 经 DXC 编译的 SPIR-V(cmake/MirfakShaders.cmake)。\n";
    Text += "// 生成规则: Params = UBO 成员; LayoutEntries 仅 set0; push constant 见各节注释。\n";
    Text += "// ============================================================================\n";

    std::string Summary;
    for (auto& [Key, Paths] : Groups) {
        std::vector<Module> Stages;
        Stages.reserve(Paths.size());
        for (std::string const& P : Paths) {
            Stages.push_back(ParseModule(P));
        }
        GroupResult G = MergeGroup(std::move(Key), std::move(Stages));
        EmitGroup(Text, G);

        // 构建日志摘要。
        std::string Line = G.Key + ": ";
        for (Module const& M : G.Stages) {
            Line += M.FileName + "(" + std::string(StageDisplayName(M.ExecModel)) + ") ";
        }
        Line += "→ 参数 " + std::to_string(G.Params.size())
             + ", set0 绑定 " + std::to_string(std::count_if(G.Bindings.begin(), G.Bindings.end(),
                                                             [](GroupBinding const& B) { return B.Set == 0; }))
             + ", push " + std::to_string(G.Push.Size) + "B";
        Summary += Line + "\n";
    }

    WriteIfChanged(OutPath, Text);
    std::fprintf(stdout, "[ShaderReflect] 生成 %s\n%s", OutPath.c_str(), Summary.c_str());
    return 0;
}

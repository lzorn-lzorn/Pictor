#pragma once
// =============================================================================
//  WasmHost.hpp —— infra::reflect → WebAssembly(WAMR) 宿主桥接层（消费者适配器）
//
//  核心思想: WASM 只有 C ABI(基本类型 + 线性内存), 而反射注册表里的 API 是
//  C++ 签名(类/引用/string/重载/默认参数)。本层在二者之间架一座"数据驱动的
//  调用桥":
//
//    1. bake()       : 遍历 TypeRegistry 已发布元数据, 把每个构造器/方法/
//                      字段/属性/自由函数/注入对象烘焙成一个 ApiEntry:
//                      { apiId, SlotPlan[](参数槽位布局), Invoker, 返回形态 }。
//                      —— 这就是"由反射自动生成 C API"的运行时形态。
//    2. C thunk 集   : 固定 9 个 extern "C" 函数 pictor_dispatch0..8
//                      (env, fn, s0..s7), 签名统一 "($iI...I)I"。WASM 侧把
//                      所有实参压成 i64 槽位(f64 位重解释、字符串 = (addr,len)
//                      两槽、对象 = i64 句柄), 宿主按 SlotPlan 把槽位还原成
//                      ValueRef → CallFrame → Invoker, 再把结果压回 i64。
//    3. 句柄表       : i64 句柄 → {TypeMeta*, ValueBox/裸存储, refcount}。
//                      owned/borrow 两种语义, pictor_release 释放。
//    4. Zig 绑定     : 同一份 ApiEntry 表驱动文本生成, 写出 script/binding/
//                      pictor.zig(类型/枚举/包装函数/apiId 常量)。宿主与
//                      脚本两侧由同一数据源保证 ABI 一致。
//
//  安全边界: 每个 C thunk 是异常隔离墙(infra 异常绝不跨 C 帧); 线性内存访问
//  全部先 wasm_runtime_validate_app_addr 再 addr_app_to_native; 脚本只能触达
//  白名单 API 表, 无法构造任意宿主指针。
// =============================================================================

#include <infra/reflect/Reflect.hpp>
#include <wasm_export.h>

#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace infra {

// extern "C" thunk 前置声明(WAMR 按符号名注册; 定义在类后)
extern "C" uint64_t pictor_dispatch0(wasm_exec_env_t, uint32_t);
extern "C" uint64_t pictor_dispatch1(wasm_exec_env_t, uint32_t, uint64_t);
extern "C" uint64_t pictor_dispatch2(wasm_exec_env_t, uint32_t, uint64_t, uint64_t);
extern "C" uint64_t pictor_dispatch3(wasm_exec_env_t, uint32_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t pictor_dispatch4(wasm_exec_env_t, uint32_t, uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t pictor_dispatch5(wasm_exec_env_t, uint32_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t pictor_dispatch6(wasm_exec_env_t, uint32_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t pictor_dispatch7(wasm_exec_env_t, uint32_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t pictor_dispatch8(wasm_exec_env_t, uint32_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" void pictor_release(wasm_exec_env_t, uint64_t);
extern "C" uint64_t pictor_error_copy(wasm_exec_env_t, uint64_t, uint64_t);
extern "C" void pictor_log(wasm_exec_env_t, uint64_t, uint64_t);

// ───────────────────────────── 形状辅助(内部实现) ─────────────────────────────

namespace wasm {

inline const TypeMeta *leafOf(uint32_t Shape) {
    if (Shape == infra::GNoShape)
        return nullptr;
    const TypeShape &TypeShapeSlot = TypeRegistry::instance().shape(Shape);
    if (TypeShapeSlot.Kind == ETypeKind::UserClass || TypeShapeSlot.Kind == ETypeKind::Enum)
        return TypeRegistry::instance().findByHash(TypeShapeSlot.LeafHash);
    if (TypeShapeSlot.Pointee != infra::GNoShape)
        return leafOf(TypeShapeSlot.Pointee);
    return nullptr;
}

// 下钻 Reference/Pointer, 取"值形状"(字符串引用/指针 → String 类; 对象引用/指针 → UserClass)
inline uint32_t valueShape(uint32_t Shape) {
    while (Shape != infra::GNoShape) {
        const TypeShape &TypeShapeSlot = TypeRegistry::instance().shape(Shape);
        if (TypeShapeSlot.Kind == ETypeKind::Reference || TypeShapeSlot.Kind == ETypeKind::Pointer) {
            Shape = TypeShapeSlot.Pointee;
            continue;
        }
        break;
    }
    return Shape;
}

// 顶层形状类别(决定 ABI 槽位策略)
enum class AbiKind : uint8_t {
    Void, Scalar,      // Bool/Int/UInt/Float/Enum → i64 值槽
    String,            // String/StringView/CString → (addr,len) 两槽 / 出参缓冲
    Handle,            // UserClass/Pointer/Reference → i64 句柄槽
    Unsupported,       // SmartPointer/Optional/Container/Function(ABI 层跳过)
};

inline AbiKind abiKindOf(uint32_t Shape) {
    const uint32_t ValueShape = valueShape(Shape);
    if (ValueShape == infra::GNoShape)
        return AbiKind::Void;
    const TypeShape &TypeShapeSlot = TypeRegistry::instance().shape(ValueShape);
    switch (TypeShapeSlot.Kind) {
        case ETypeKind::Void:      return AbiKind::Void;
        case ETypeKind::Bool:
        case ETypeKind::Int:
        case ETypeKind::UInt:
        case ETypeKind::Float:
        case ETypeKind::Enum:      return AbiKind::Scalar;
        case ETypeKind::String:
        case ETypeKind::StringView:
        case ETypeKind::CString:   return AbiKind::String;
        case ETypeKind::UserClass: return AbiKind::Handle;
        default:                   return AbiKind::Unsupported;
    }
}

inline uint64_t scalarToSlot(const TypeShape &Shape, const void *Data) {
    switch (Shape.Kind) {
        case ETypeKind::Bool:   return *static_cast<const bool *>(Data) ? 1 : 0;
        case ETypeKind::Int:
            switch (Shape.Width) {
                case 1:  return static_cast<uint64_t>(static_cast<int64_t>(*static_cast<const int8_t *>(Data)));
                case 2:  return static_cast<uint64_t>(static_cast<int64_t>(*static_cast<const int16_t *>(Data)));
                case 4:  return static_cast<uint64_t>(static_cast<int64_t>(*static_cast<const int32_t *>(Data)));
                default: return *static_cast<const uint64_t *>(Data);
            }
        case ETypeKind::UInt:
            switch (Shape.Width) {
                case 1:  return *static_cast<const uint8_t *>(Data);
                case 2:  return *static_cast<const uint16_t *>(Data);
                case 4:  return *static_cast<const uint32_t *>(Data);
                default: return *static_cast<const uint64_t *>(Data);
            }
        case ETypeKind::Float:
            if (Shape.Width == 4)
                return static_cast<uint64_t>(std::bit_cast<uint32_t>(*static_cast<const float *>(Data)));
            return std::bit_cast<uint64_t>(*static_cast<const double *>(Data));
        case ETypeKind::Enum: {
            const TypeMeta *Meta = TypeRegistry::instance().findByHash(Shape.LeafHash);
            if (Meta && Meta->Ops.ToUnderlying)
                return static_cast<uint64_t>(Meta->Ops.ToUnderlying(Data));
            return 0;
        }
        default: return 0;
    }
}

inline void slotToScalar(uint64_t Slot, const TypeShape &Shape, void *Storage) {
    std::memset(Storage, 0, 8);
    switch (Shape.Kind) {
        case ETypeKind::Bool:  *static_cast<bool *>(Storage) = Slot != 0; break;
        case ETypeKind::Int:
            switch (Shape.Width) {
                case 1:  *static_cast<int8_t *>(Storage)  = static_cast<int8_t>(Slot); break;
                case 2:  *static_cast<int16_t *>(Storage) = static_cast<int16_t>(Slot); break;
                case 4:  *static_cast<int32_t *>(Storage) = static_cast<int32_t>(Slot); break;
                default: *static_cast<int64_t *>(Storage) = static_cast<int64_t>(Slot); break;
            }
            break;
        case ETypeKind::UInt:
            switch (Shape.Width) {
                case 1:  *static_cast<uint8_t *>(Storage)  = static_cast<uint8_t>(Slot); break;
                case 2:  *static_cast<uint16_t *>(Storage) = static_cast<uint16_t>(Slot); break;
                case 4:  *static_cast<uint32_t *>(Storage) = static_cast<uint32_t>(Slot); break;
                default: *static_cast<uint64_t *>(Storage) = Slot; break;
            }
            break;
        case ETypeKind::Float:
            if (Shape.Width == 4)
                *static_cast<float *>(Storage) = std::bit_cast<float>(static_cast<uint32_t>(Slot));
            else
                *static_cast<double *>(Storage) = std::bit_cast<double>(Slot);
            break;
        case ETypeKind::Enum: {
            const TypeMeta *Meta = TypeRegistry::instance().findByHash(Shape.LeafHash);
            if (Meta && Meta->Ops.FromUnderlying)
                Meta->Ops.FromUnderlying(Storage, static_cast<int64_t>(Slot));
            break;
        }
        default: break;
    }
}

} // namespace wasm

// ───────────────────────────── 句柄表 ─────────────────────────────

class HandleTable {
public:
    static constexpr uint64_t Magic = 0xCA9E11Aull;

    struct Lookup {
        const TypeMeta *Meta = nullptr;
        void *Data = nullptr;
        EStorageKind Kind = EStorageKind::Value;
        Anchor KeepAlive;
        bool IsConst = false;
    };

private:
    struct HandleEntry {
        const TypeMeta *Meta = nullptr;
        ValueBox Box;
        void *OwnedMem = nullptr;
        uint32_t RefCount = 0;
    };

public:
    [[nodiscard]] uint64_t create(const TypeMeta *Meta, ValueBox &&Box) {
        std::scoped_lock Lock(Mutex);
        HandleEntry Entry;
        Entry.Meta = Meta;
        Entry.Box = std::move(Box);
        Entry.RefCount = 1;
        return store(std::move(Entry));
    }

    // 构造器路径: 接管已构造的裸存储(析构 + aligned delete)
    [[nodiscard]] uint64_t createRaw(const TypeMeta *Meta, void *Memory) {
        std::scoped_lock Lock(Mutex);
        HandleEntry Entry;
        Entry.Meta = Meta;
        Entry.OwnedMem = Memory;
        Entry.RefCount = 1;
        return store(std::move(Entry));
    }

    [[nodiscard]] Lookup lookup(uint64_t Id) const {
        std::scoped_lock Lock(Mutex);
        Lookup Out;
        if ((Id >> 32) != Magic)
            return Out;
        const uint32_t Slot = static_cast<uint32_t>(Id & 0xFFFFFFFFu);
        if (Slot == 0 || Slot > Entries.size() || Entries[Slot - 1].RefCount == 0)
            return Out;
        const HandleEntry &Entry = Entries[Slot - 1];
        Out.Meta = Entry.Meta;
        if (Entry.OwnedMem) {
            Out.Data = Entry.OwnedMem;
            Out.Kind = EStorageKind::Value;
        } else {
            Out.Data = const_cast<void *>(Entry.Box.raw());
            Out.Kind = Entry.Box.kind();
            Out.IsConst = Entry.Box.ref().IsConst;
            Out.KeepAlive = Entry.Box.anchor();
        }
        return Out;
    }

    void release(uint64_t Id) {
        std::scoped_lock Lock(Mutex);
        if ((Id >> 32) != Magic)
            return;
        const uint32_t Slot = static_cast<uint32_t>(Id & 0xFFFFFFFFu);
        if (Slot == 0 || Slot > Entries.size() || Entries[Slot - 1].RefCount == 0)
            return;
        HandleEntry &Entry = Entries[Slot - 1];
        if (--Entry.RefCount == 0) {
            if (Entry.OwnedMem) {
                if (Entry.Meta->Ops.Destroy)
                    Entry.Meta->Ops.Destroy(Entry.OwnedMem);
                ::operator delete(Entry.OwnedMem, std::align_val_t{Entry.Meta->Alignment});
                Entry.OwnedMem = nullptr;
            } else {
                Entry.Box.reset();
            }
            Entry.Meta = nullptr;
            FreeList.push_back(Slot - 1);
        }
    }

    [[nodiscard]] size_t aliveCount() const {
        std::scoped_lock Lock(Mutex);
        size_t AliveCount = 0;
        for (const HandleEntry &Entry : Entries)
            AliveCount += Entry.RefCount > 0;
        return AliveCount;
    }

private:
    [[nodiscard]] uint64_t store(HandleEntry &&Entry) {
        size_t Slot;
        if (!FreeList.empty()) {
            Slot = FreeList.back();
            FreeList.pop_back();
            Entries[Slot] = std::move(Entry);
        } else {
            Slot = Entries.size();
            Entries.push_back(std::move(Entry));
        }
        return (Magic << 32) | static_cast<uint32_t>(Slot + 1);
    }

    mutable std::mutex Mutex;
    std::vector<HandleEntry> Entries;
    std::vector<size_t> FreeList;
};

// ───────────────────────────── API 表 ─────────────────────────────

enum class ApiKind : uint8_t {
    Ctor, Method, Static, FieldGet, FieldSet, PropertyGet, PropertySet, Function, Global,
    OpsToString,   // TypeOps::ToString 自动桥接(operator<< / to_string)
    OpsEquals,     // TypeOps::Equals 自动桥接(operator==)
};

struct SlotPlan {
    char Kind = 'I';                       // 'I' 标量/句柄 | 'S' 字符串入参 | 'B' 出参缓冲
    uint32_t Shape = infra::GNoShape;
    const TypeMeta *Leaf = nullptr;
    bool Nullable = false;                 // Pointer 形状允许句柄 0
};

enum class ReturnKind : uint8_t { Void, Scalar, String, Handle };

struct ApiEntry {
    uint32_t Id = 0;
    std::string Name;                      // Zig 侧符号名(如 "Vec3_add")
    std::string Doc;
    ApiKind Kind = ApiKind::Function;
    const TypeMeta *Meta = nullptr;        // 所属类型 / 全局注入类型
    std::vector<SlotPlan> Slots;           // 实参槽(不含 fn)
    bool HasSelf = false;
    ReturnKind Return = ReturnKind::Void;
    uint32_t ReturnShape = infra::GNoShape;
    const TypeMeta *ReturnLeaf = nullptr;
    Invoker Invoke = nullptr;
    const ConstructorMeta *Ctor = nullptr;
    const MethodMeta *Method = nullptr;
    const FieldMeta *Field = nullptr;
    const PropertyMeta *Property = nullptr;
    bool IsSetter = false;
    size_t GlobalIndex = 0;
    const ModuleMeta *OwnerModule = nullptr;   // Function 条目的归属模块(命名空间容器树用)
};

// 模块镜像: 模块注册进 TypeRegistry(REFL_MODULES), 烘焙期按注册表遍历 ——
// 无需旁路镜像(Registry.Modules 为 deque 存储, ModuleMeta 指针跨注册保持稳定)。

/**
 * @brief 反射 → WASM Host ABI 烘焙器(单例; bake 一次, 复用多次)
 */
class WasmHostAbi {
public:
    static constexpr uint32_t MaxSlots = 8;

private:
    struct GlobalSlot {
        std::string Name;
        const TypeMeta *Meta = nullptr;
        void *Ptr = nullptr;
        Anchor KeepAlive;
    };

public:
    static WasmHostAbi &current() {
        static WasmHostAbi Instance;
        return Instance;
    }

    // ───────────────────────── 烘焙 ─────────────────────────

    std::string bake() {
        std::string Report;
        Apis.clear();
        SkippedWarnings.clear();

        for (const TypeMeta *Meta : TypeRegistry::instance().allTypes()) {
            if (Meta->Kind == ETypeKind::Enum)
                continue;
            const std::string TypeName = sanitizeName(Meta->Name);

            for (const ConstructorMeta &Ctor : Meta->Constructors) {
                std::string Name = TypeName + "_new";
                if (!Ctor.Name.empty())
                    Name += "_" + sanitizeName(Ctor.Name);
                bakeCallable(Name, Ctor.Params, Ctor.Invoke, infra::GNoShape,
                             ApiKind::Ctor, Meta, &Ctor, nullptr, nullptr, nullptr, false);
            }
            for (const OverloadGroup &Group : Meta->Methods) {
                const size_t OverloadCount = Group.Overloads.size();
                for (size_t Index = 0; Index < OverloadCount; ++Index) {
                    const MethodMeta &Method = Group.Overloads[Index];
                    if (Method.IsDeleted)
                        continue;
                    std::string Name = TypeName + "_" + sanitizeName(Group.Name);
                    if (OverloadCount > 1 && Index > 0)
                        Name += "_o" + std::to_string(Index + 1);
                    bakeCallable(Name, Method.Params, Method.Invoke, Method.ReturnShape,
                                 Method.IsStatic ? ApiKind::Static : ApiKind::Method,
                                 Meta, nullptr, &Method, nullptr, nullptr, false);
                }
            }
            for (const FieldMeta &Field : Meta->Fields) {
                if (Field.IsStatic)
                    continue;
                bakeField(Meta, TypeName, Field);
            }
            for (const PropertyMeta &Property : Meta->Properties)
                bakeProperty(Meta, TypeName, Property);

            // TypeOps 自动桥接: operator== / operator<< 无需注册条目,
            // 按类型特征位自动生成 eq() / toString() 脚本 API
            if (hasTrait(Meta->Traits, ETraitFlag::HasEquals) && Meta->Ops.Equals)
                bakeOpsEquals(Meta, TypeName);
            if (hasTrait(Meta->Traits, ETraitFlag::HasToString) && Meta->Ops.ToString)
                bakeOpsToString(Meta, TypeName);
        }

        // 自由函数模块: 注册表模块容器(REFL_MODULES 注册)直接作为烘焙源
        for (size_t ModuleIndex = 0;
             ModuleIndex < TypeRegistry::instance().moduleCount(); ++ModuleIndex) {
            const ModuleMeta *Mod = TypeRegistry::instance().moduleAt(ModuleIndex);
            for (const OverloadGroup &Group : Mod->Functions) {
                const size_t OverloadCount = Group.Overloads.size();
                for (size_t Index = 0; Index < OverloadCount; ++Index) {
                    const MethodMeta &Method = Group.Overloads[Index];
                    std::string Name = "fn_" + sanitizeName(Mod->Name) + "_" +
                                       sanitizeName(Group.Name);
                    if (OverloadCount > 1 && Index > 0)
                        Name += "_o" + std::to_string(Index + 1);
                    bakeCallable(Name, Method.Params, Method.Invoke, Method.ReturnShape,
                                 ApiKind::Function, nullptr, nullptr, &Method, nullptr, nullptr,
                                 false, Mod);
                }
            }
        }

        // 注入的全局对象 → borrow 句柄 API
        for (size_t I = 0; I < Globals.size(); ++I) {
            const GlobalSlot &Global = Globals[I];
            ApiEntry Entry;
            Entry.Id = static_cast<uint32_t>(Apis.size());
            Entry.Name = Global.Name;
            Entry.Doc = "host-injected object: " +
                    (Global.Meta ? Global.Meta->Id.QualifiedName : "?");
            Entry.Kind = ApiKind::Global;
            Entry.Meta = Global.Meta;
            Entry.Return = ReturnKind::Handle;
            Entry.ReturnLeaf = Global.Meta;
            Entry.ReturnShape = Global.Meta ? Global.Meta->SelfShape : infra::GNoShape;
            Entry.GlobalIndex = I;
            Apis.push_back(std::move(Entry));
        }

        buildNativeSymbols();
        ZigSource = generateZigSource();

        Report += "WasmHostAbi baked " + std::to_string(Apis.size()) + " APIs";
        if (!SkippedWarnings.empty()) {
            Report += ", skipped " + std::to_string(SkippedWarnings.size()) + ":\n";
            for (const std::string &Warning : SkippedWarnings)
                Report += "  [skip] " + Warning + "\n";
        }
        return Report;
    }

    /** 注入宿主对象(脚本侧 borrow 句柄访问, 宿主保活); bake() 时并入 API 表 */
    void installGlobal(std::string Name, const TypeMeta *Meta, void *Ptr,
                       Anchor KeepAlive = {}) {
        Globals.push_back(GlobalSlot{sanitizeName(std::move(Name)), Meta, Ptr,
                                     std::move(KeepAlive)});
    }

    // ───────────────────────── 执行 ─────────────────────────

    uint64_t dispatch(wasm_exec_env_t ExecEnv, uint32_t ApiId, const uint64_t *Slots,
                      uint32_t SlotCount) {
        wasm_module_inst_t Instance = wasm_runtime_get_module_inst(ExecEnv);
        LastError.clear();
        try {
            if (ApiId >= Apis.size()) {
                LastError = "invalid api id " + std::to_string(ApiId);
                return 0;
            }
            const ApiEntry &Api = Apis[ApiId];

            ScratchFrame Scratch;
            std::vector<ValueBox> TempStrings;
            std::deque<std::string_view> StringViewPool;
            std::vector<uint64_t> ScalarStorage;
            ScalarStorage.reserve(Api.Slots.size());
            std::vector<ValueRef> Args;
            Args.reserve(Api.Slots.size());

            size_t Cursor = 0;
            uint64_t SelfHandle = 0;
            char *OutputBuffer = nullptr;
            uint64_t OutputCapacity = 0;

            if (Api.HasSelf) {
                if (SlotCount < Cursor + 1) { LastError = "missing self slot"; return 0; }
                SelfHandle = Slots[Cursor++];
            }

            for (const SlotPlan &Plan : Api.Slots) {
                if (SlotCount < Cursor + (Plan.Kind == 'B' ? 2 : Plan.Kind == 'S' ? 2 : 1)) {
                    LastError = "missing argument slot";
                    return 0;
                }
                if (Plan.Kind == 'S') {
                    const uint64_t Addr = Slots[Cursor++];
                    const uint64_t Len = Slots[Cursor++];
                    const char *Native = nullptr;
                    if (Len > 0) {
                        if (!wasm_runtime_validate_app_addr(Instance, Addr, Len) ||
                            !(Native = static_cast<const char *>(
                                  wasm_runtime_addr_app_to_native(Instance, Addr)))) {
                            LastError = "string argument out of linear memory bounds";
                            return 0;
                        }
                    } else {
                        Native = "";
                    }
                    const TypeShape &Shape =
                        TypeRegistry::instance().shape(wasm::valueShape(Plan.Shape));
                    if (Shape.Kind == ETypeKind::CString) {
                        Args.push_back(ValueRef{nullptr, const_cast<char *>(Native),
                                                false, EStorageKind::Borrow, {}});
                    } else if (Shape.Kind == ETypeKind::StringView) {
                        StringViewPool.push_back(std::string_view(Native, static_cast<size_t>(Len)));
                        Args.push_back(ValueRef{nullptr, &StringViewPool.back(), false,
                                                EStorageKind::Borrow, {}});
                    } else {
                        TempStrings.push_back(makeStringBox(Native, Len));
                        Args.push_back(TempStrings.back().ref());
                    }
                } else if (Plan.Kind == 'B') {
                    const uint64_t Buffer = Slots[Cursor++];
                    OutputCapacity = Slots[Cursor++];
                    OutputBuffer = nullptr;
                    if (Buffer != 0 && OutputCapacity != 0) {
                        if (!wasm_runtime_validate_app_addr(Instance, Buffer, OutputCapacity) ||
                            !(OutputBuffer = static_cast<char *>(
                                  wasm_runtime_addr_app_to_native(Instance, Buffer)))) {
                            LastError = "output buffer out of linear memory bounds";
                            return 0;
                        }
                    }
                } else {
                    const uint64_t Slot = Slots[Cursor++];
                    const TypeShape &Shape =
                        TypeRegistry::instance().shape(wasm::valueShape(Plan.Shape));
                    if (Shape.Kind == ETypeKind::UserClass) {
                        if (Slot == 0 && Plan.Nullable) {
                            Args.push_back(ValueRef{Plan.Leaf, nullptr, false,
                                                    EStorageKind::Borrow, {}});
                            continue;
                        }
                        auto Lookup = Handles.lookup(Slot);
                        if (!Lookup.Data || (Plan.Leaf && Lookup.Meta != Plan.Leaf)) {
                            LastError = "invalid object handle for argument";
                            return 0;
                        }
                        Args.push_back(ValueRef{Lookup.Meta, Lookup.Data, Lookup.IsConst,
                                                Lookup.Kind, Lookup.KeepAlive});
                    } else {
                        ScalarStorage.push_back(0);
                        wasm::slotToScalar(Slot, Shape, &ScalarStorage.back());
                        Args.push_back(ValueRef{nullptr, &ScalarStorage.back(), false,
                                                EStorageKind::Borrow, {}});
                    }
                }
            }

            // —— 组装 CallFrame 并调用 ——
            CallFrame Frame;
            Frame.Args = Args;
            Frame.Scratch = &Scratch;
            ValueBox Result;
            if (Api.Return != ReturnKind::Void)
                Frame.Result = &Result;

            switch (Api.Kind) {
                case ApiKind::Ctor: {
                    void *Memory = ::operator new(Api.Meta->Size,
                                               std::align_val_t{Api.Meta->Alignment});
                    Frame.Self = Memory;
                    try {
                        Api.Invoke(Frame);
                    } catch (...) {
                        ::operator delete(Memory, std::align_val_t{Api.Meta->Alignment});
                        throw;
                    }
                    return Handles.createRaw(Api.Meta, Memory);
                }
                case ApiKind::FieldGet: {
                    auto Lookup = selfLookup(SelfHandle, Api);
                    if (!Lookup.Data) return 0;
                    Api.Field->Access.Get(Lookup.Data, Result);
                    break;
                }
                case ApiKind::FieldSet: {
                    auto Lookup = selfLookup(SelfHandle, Api);
                    if (!Lookup.Data) return 0;
                    Api.Field->Access.Set(Lookup.Data, Args.empty() ? ValueRef{} : Args[0]);
                    break;
                }
                case ApiKind::OpsToString: {
                    auto Lookup = selfLookup(SelfHandle, Api);
                    if (!Lookup.Data) return 0;
                    auto *Text = new std::string;
                    Api.Meta->Ops.ToString(Lookup.Data, *Text);
                    Result.reset();
                    Result = ValueBox::adopt(nullptr, EStorageKind::Unique, Text,
                                             +[](void *Storage) {
                                                 delete static_cast<std::string *>(Storage);
                                             });
                    break;
                }
                case ApiKind::OpsEquals: {
                    auto Lookup = selfLookup(SelfHandle, Api);
                    if (!Lookup.Data) return 0;
                    const void *Other = Args.empty() ? nullptr : Args[0].Data;
                    const bool EqualsResult = Other != nullptr && Api.Meta->Ops.Equals(Lookup.Data, Other);
                    Result.assignTrivial(&EqualsResult, sizeof(EqualsResult));
                    break;
                }
                case ApiKind::Global: {
                    if (Api.GlobalIndex >= Globals.size() || !Globals[Api.GlobalIndex].Ptr) {
                        LastError = "global not installed";
                        return 0;
                    }
                    const GlobalSlot &Global = Globals[Api.GlobalIndex];
                    return Handles.create(Global.Meta,
                                          ValueBox::borrow(Global.Meta, Global.Ptr, false, Global.KeepAlive));
                }
                case ApiKind::Method:
                case ApiKind::PropertyGet:
                case ApiKind::PropertySet:
                case ApiKind::Static:
                case ApiKind::Function:
                default: {
                    if (Api.HasSelf) {
                        auto Lookup = selfLookup(SelfHandle, Api);
                        if (!Lookup.Data) return 0;
                        Frame.Self = Lookup.Data;
                        Frame.SelfAnchor = Lookup.KeepAlive;
                    }
                    Api.Invoke(Frame);
                    break;
                }
            }

            return boxToSlot(Api, Result, OutputBuffer, OutputCapacity);
        } catch (const std::exception &Entry) {
            LastError = std::string("C++ exception: ") + Entry.what();
            return 0;
        } catch (...) {
            LastError = "unknown C++ exception";
            return 0;
        }
    }

    [[nodiscard]] const std::string &lastError() const { return LastError; }
    // 非 const: WAMR 注册期会对符号表排序
    [[nodiscard]] std::vector<NativeSymbol> &nativeSymbols() { return Symbols; }
    [[nodiscard]] const std::vector<NativeSymbol> &nativeSymbols() const { return Symbols; }
    [[nodiscard]] const std::string &zigSource() const { return ZigSource; }
    [[nodiscard]] const std::vector<ApiEntry> &apis() const { return Apis; }
    [[nodiscard]] size_t aliveHandles() const { return Handles.aliveCount(); }
    void releaseHandle(uint64_t Handle) { Handles.release(Handle); }

private:
    // ── 烘焙辅助 ──

    void bakeCallable(const std::string &Name, const std::vector<infra::ParamMeta> &Params,
                      Invoker Invoke, uint32_t ReturnShape, ApiKind Kind, const TypeMeta *Meta,
                      const ConstructorMeta *Ctor, const MethodMeta *Method,
                      const FieldMeta *Field, const PropertyMeta *Property,
                      bool IsSetter, const ModuleMeta *OwnerModule = nullptr) {
        ApiEntry Entry;
        Entry.Id = static_cast<uint32_t>(Apis.size());
        Entry.Name = Name;
        Entry.Kind = Kind;
        Entry.Meta = Meta;
        Entry.Invoke = Invoke;
        Entry.Ctor = Ctor;
        Entry.Method = Method;
        Entry.Field = Field;
        Entry.Property = Property;
        Entry.IsSetter = IsSetter;
        Entry.OwnerModule = OwnerModule;
        Entry.HasSelf = (Kind == ApiKind::Method || Kind == ApiKind::PropertyGet ||
                     Kind == ApiKind::PropertySet);

        uint32_t Used = Entry.HasSelf ? 1 : 0;
        for (const infra::ParamMeta &Path : Params) {
            const wasm::AbiKind ParamAbiKind = wasm::abiKindOf(Path.Shape);
            if (ParamAbiKind == wasm::AbiKind::Unsupported) {
                SkippedWarnings.push_back(Name + " (unsupported param shape)");
                return;
            }
            if (ParamAbiKind == wasm::AbiKind::Void)
                continue;
            SlotPlan Plan;
            Plan.Shape = Path.Shape;
            Plan.Leaf = wasm::leafOf(Path.Shape);
            Plan.Nullable = Path.Nullable;
            Plan.Kind = ParamAbiKind == wasm::AbiKind::String ? 'S' : 'I';
            Used += Plan.Kind == 'S' ? 2 : 1;
            Entry.Slots.push_back(Plan);
        }

        // 返回形态(构造器固定返回 owned 句柄)
        if (Kind == ApiKind::Ctor) {
            Entry.Return = ReturnKind::Handle;
            Entry.ReturnLeaf = Meta;
            Entry.ReturnShape = Meta->SelfShape;
        } else {
            const wasm::AbiKind ReturnAbiKind = wasm::abiKindOf(ReturnShape);
            if (ReturnAbiKind == wasm::AbiKind::Unsupported) {
                SkippedWarnings.push_back(Name + " (unsupported return shape)");
                return;
            }
            switch (ReturnAbiKind) {
                case wasm::AbiKind::Void:   Entry.Return = ReturnKind::Void; break;
                case wasm::AbiKind::Scalar: Entry.Return = ReturnKind::Scalar; break;
                case wasm::AbiKind::String:
                    Entry.Return = ReturnKind::String;
                    Entry.Slots.push_back(SlotPlan{'B', infra::GNoShape, nullptr, false});
                    Used += 2;
                    break;
                case wasm::AbiKind::Handle:
                    Entry.Return = ReturnKind::Handle;
                    Entry.ReturnLeaf = wasm::leafOf(ReturnShape);
                    break;
                default: break;
            }
            Entry.ReturnShape = ReturnShape;
        }
        if (Used > MaxSlots) {
            SkippedWarnings.push_back(Name + " (too many slots: " + std::to_string(Used) + ")");
            return;
        }
        Entry.Doc = describeApi(Entry);
        Apis.push_back(std::move(Entry));
    }

    void bakeField(const TypeMeta *Meta, const std::string &TypeName, const FieldMeta &Field) {
        const wasm::AbiKind ParamAbiKind = wasm::abiKindOf(Field.Shape);
        // get
        {
            ApiEntry Entry;
            Entry.Id = static_cast<uint32_t>(Apis.size());
            Entry.Name = TypeName + "_get_" + sanitizeName(Field.Name);
            Entry.Kind = ApiKind::FieldGet;
            Entry.Meta = Meta;
            Entry.HasSelf = true;
            Entry.Field = &Field;
            Entry.ReturnShape = Field.Shape;
            Entry.ReturnLeaf = wasm::leafOf(Field.Shape);
            switch (ParamAbiKind) {
                case wasm::AbiKind::Void:   Entry.Return = ReturnKind::Void; break;
                case wasm::AbiKind::Scalar: Entry.Return = ReturnKind::Scalar; break;
                case wasm::AbiKind::String:
                    Entry.Return = ReturnKind::String;
                    Entry.Slots.push_back(SlotPlan{'B', infra::GNoShape, nullptr, false});
                    break;
                case wasm::AbiKind::Handle: Entry.Return = ReturnKind::Handle; break;
                case wasm::AbiKind::Unsupported:
                    SkippedWarnings.push_back(Entry.Name + " (field shape unsupported)");
                    return;
            }
            Entry.Doc = "field read: " + TypeName + "." + Field.Name;
            Apis.push_back(std::move(Entry));
        }
        // set
        if (!Field.IsConst) {
            if (ParamAbiKind == wasm::AbiKind::Unsupported) {
                SkippedWarnings.push_back(TypeName + "_set_" + sanitizeName(Field.Name) +
                                          " (field shape unsupported)");
                return;
            }
            ApiEntry Entry;
            Entry.Id = static_cast<uint32_t>(Apis.size());
            Entry.Name = TypeName + "_set_" + sanitizeName(Field.Name);
            Entry.Kind = ApiKind::FieldSet;
            Entry.Meta = Meta;
            Entry.HasSelf = true;
            Entry.Field = &Field;
            Entry.Return = ReturnKind::Void;
            SlotPlan Plan;
            Plan.Shape = Field.Shape;
            Plan.Leaf = wasm::leafOf(Field.Shape);
            Plan.Kind = ParamAbiKind == wasm::AbiKind::String ? 'S' : 'I';
            Entry.Slots.push_back(Plan);
            Entry.Doc = "field write: " + TypeName + "." + Field.Name;
            Apis.push_back(std::move(Entry));
        }
    }

    void bakeProperty(const TypeMeta *Meta, const std::string &TypeName,
                      const PropertyMeta &Property) {
        if (Property.GetterGroup < Meta->Methods.size()) {
            const MethodMeta &Method = Meta->Methods[Property.GetterGroup].Overloads[0];
            bakeCallable(TypeName + "_get_" + sanitizeName(Property.Name), Method.Params,
                         Method.Invoke, Method.ReturnShape, ApiKind::PropertyGet, Meta, nullptr,
                         &Method, nullptr, &Property, false);
        }
        if (Property.HasSetter && Property.SetterGroup < Meta->Methods.size()) {
            const MethodMeta &Method = Meta->Methods[Property.SetterGroup].Overloads[0];
            bakeCallable(TypeName + "_set_" + sanitizeName(Property.Name), Method.Params,
                         Method.Invoke, Method.ReturnShape, ApiKind::PropertySet, Meta, nullptr,
                         &Method, nullptr, &Property, true);
        }
    }

    // ── TypeOps 自动桥接条目(operator== / operator<< 无需注册, 按特征位合成) ──

    void bakeOpsEquals(const TypeMeta *Meta, const std::string &TypeName) {
        ApiEntry Entry;
        Entry.Id = static_cast<uint32_t>(Apis.size());
        Entry.Name = TypeName + "_eq";
        Entry.Kind = ApiKind::OpsEquals;
        Entry.Meta = Meta;
        Entry.HasSelf = true;
        Entry.Return = ReturnKind::Scalar;
        Entry.ReturnShape = TypeRegistry::instance().internShape(infra::impl::GShapeNodeOf<bool>);
        SlotPlan Other;
        Other.Kind = 'I';
        Other.Shape = Meta->SelfShape;
        Other.Leaf = Meta;
        Entry.Slots.push_back(Other);
        Entry.Doc = "operator== (TypeOps::Equals 自动桥接, 无需注册条目)";
        Apis.push_back(std::move(Entry));
    }

    void bakeOpsToString(const TypeMeta *Meta, const std::string &TypeName) {
        ApiEntry Entry;
        Entry.Id = static_cast<uint32_t>(Apis.size());
        Entry.Name = TypeName + "_toString";
        Entry.Kind = ApiKind::OpsToString;
        Entry.Meta = Meta;
        Entry.HasSelf = true;
        Entry.Return = ReturnKind::String;
        Entry.ReturnShape =
            TypeRegistry::instance().internShape(infra::impl::GShapeNodeOf<std::string>);
        Entry.Slots.push_back(SlotPlan{'B', infra::GNoShape, nullptr, false});  // 出参缓冲
        Entry.Doc = "operator<< / to_string (TypeOps::ToString 自动桥接, 无需注册条目)";
        Apis.push_back(std::move(Entry));
    }

    [[nodiscard]] std::string describeApi(const ApiEntry &Entry) const {
        std::ostringstream Stream;
        Stream << Entry.Name << "(";
        bool First = true;
        if (Entry.HasSelf) { Stream << "self"; First = false; }
        for (const SlotPlan &Plan : Entry.Slots) {
            if (!First) Stream << ", ";
            Stream << (Plan.Kind == 'S' ? "str" : Plan.Kind == 'B' ? "outbuf" : "arg");
            First = false;
        }
        Stream << ")";
        return Stream.str();
    }

    // ── 执行辅助 ──

    [[nodiscard]] HandleTable::Lookup selfLookup(uint64_t SelfHandle, const ApiEntry &Api) {
        auto Lookup = Handles.lookup(SelfHandle);
        if (!Lookup.Data || !Api.Meta || Lookup.Meta != Api.Meta) {
            LastError = "invalid self handle for " + Api.Name;
            return {};
        }
        return Lookup;
    }

    [[nodiscard]] static ValueBox makeStringBox(const char *Data, uint64_t Len) {
        auto *Text = new std::string(Data, static_cast<size_t>(Len));
        return ValueBox::adopt(nullptr, EStorageKind::Unique, Text,
                               +[](void *Storage) { delete static_cast<std::string *>(Storage); });
    }

    uint64_t boxToSlot(const ApiEntry &Api, ValueBox &Result,
                       char *OutputBuffer, uint64_t OutputCapacity) {
        switch (Api.Return) {
            case ReturnKind::Void:
                return 0;
            case ReturnKind::Scalar: {
                const TypeShape &Shape =
                    TypeRegistry::instance().shape(wasm::valueShape(Api.ReturnShape));
                return wasm::scalarToSlot(Shape, Result.raw());
            }
            case ReturnKind::String: {
                if (!Result.hasValue())
                    return 0;
                const TypeShape &Shape =
                    TypeRegistry::instance().shape(wasm::valueShape(Api.ReturnShape));
                const void *Data = Result.raw();
                std::string_view Text;
                if (Shape.Kind == ETypeKind::String) {
                    Text = *static_cast<const std::string *>(Data);
                } else if (Shape.Kind == ETypeKind::StringView) {
                    const auto *View = static_cast<const std::string_view *>(Data);
                    Text = View ? *View : std::string_view{};
                } else {
                    const char *CString = static_cast<const char *>(Data);
                    Text = CString ? std::string_view(CString) : std::string_view{};
                }
                if (!OutputBuffer)
                    return static_cast<uint64_t>(-static_cast<int64_t>(Text.size()));
                if (OutputCapacity < Text.size())
                    return static_cast<uint64_t>(-static_cast<int64_t>(Text.size()));
                std::memcpy(OutputBuffer, Text.data(), Text.size());
                return static_cast<uint64_t>(Text.size());
            }
            case ReturnKind::Handle:
            default: {
                if (!Result.hasValue())
                    return 0;
                if (Result.kind() == EStorageKind::Borrow) {
                    const bool IsConst = Result.ref().IsConst;
                    void *Data = Result.raw();
                    Anchor KeepAlive = Result.anchor();
                    return Handles.create(Api.ReturnLeaf,
                                          ValueBox::borrow(Api.ReturnLeaf, Data, IsConst,
                                                           std::move(KeepAlive)));
                }
                return Handles.create(Api.ReturnLeaf, std::move(Result));
            }
        }
    }

    // ── native 符号 ──

    [[nodiscard]] static void *toVoidPtr(auto Function) {
        void *Storage = nullptr;
        std::memcpy(&Storage, &Function, sizeof(Storage));
        return Storage;
    }

    void buildNativeSymbols() {
        Symbols.clear();
        Signatures.clear();
        auto AppendSymbol = [&](const char *Name, void *SymbolAddress, const char *Signature) {
            Signatures.push_back(Signature);
            Symbols.push_back(NativeSymbol{Name, SymbolAddress, Signatures.back().c_str(),
                                           nullptr});
        };
        AppendSymbol("pictor_dispatch0", toVoidPtr(&pictor_dispatch0), "(i)I");
        AppendSymbol("pictor_dispatch1", toVoidPtr(&pictor_dispatch1), "(iI)I");
        AppendSymbol("pictor_dispatch2", toVoidPtr(&pictor_dispatch2), "(iII)I");
        AppendSymbol("pictor_dispatch3", toVoidPtr(&pictor_dispatch3), "(iIII)I");
        AppendSymbol("pictor_dispatch4", toVoidPtr(&pictor_dispatch4), "(iIIII)I");
        AppendSymbol("pictor_dispatch5", toVoidPtr(&pictor_dispatch5), "(iIIIII)I");
        AppendSymbol("pictor_dispatch6", toVoidPtr(&pictor_dispatch6), "(iIIIIII)I");
        AppendSymbol("pictor_dispatch7", toVoidPtr(&pictor_dispatch7), "(iIIIIIII)I");
        AppendSymbol("pictor_dispatch8", toVoidPtr(&pictor_dispatch8), "(iIIIIIIII)I");
        AppendSymbol("pictor_release", toVoidPtr(&pictor_release), "(I)");
        AppendSymbol("pictor_error_copy", toVoidPtr(&pictor_error_copy), "(II)I");
        AppendSymbol("pictor_log", toVoidPtr(&pictor_log), "(II)");
    }

    // ── Zig 绑定文本生成(v2: C++ namespace → Zig 容器树, 见设计文档"两层架构") ──
    // 底层(infra::reflect)只负责如实保存 C++ 语义(命名空间逐层/属性手动通道);
    // 上层(本生成器)负责把命名空间语义退化为 Zig 结构体语义。

    static constexpr std::string_view RootNs = "pictor";  // 生成时剥离的根命名空间段

    struct ZigGenCtx {
        std::map<std::string, size_t> TypeShortCount;   // 短名 → 出现次数(唯一才生成兼容别名)
        std::map<std::string, size_t> ModShortCount;
    };

    // 命名空间段 → Zig 容器路径段(剥离根命名空间段)
    [[nodiscard]] static std::vector<std::string> nsPathOf(const std::vector<std::string> &Ns) {
        std::vector<std::string> Path;
        for (const std::string &Segment : Ns) {
            if (Path.empty() && Segment == RootNs)
                continue;
            Path.push_back(sanitizeName(Segment));
        }
        return Path;
    }

    [[nodiscard]] std::string zigTypePath(const TypeMeta *Meta) const {
        std::string Path;
        for (const std::string &Segment : nsPathOf(Meta->Namespaces))
            Path += Segment + ".";
        Path += sanitizeName(Meta->Name);
        return Path;
    }

    [[nodiscard]] std::string zigModulePath(const ModuleMeta *Meta) const {
        std::string Path;
        for (const std::string &Segment : nsPathOf(Meta->Namespaces))
            Path += Segment + ".";
        Path += sanitizeName(Meta->Name);
        return Path;
    }

    // 类型引用表达式: 兼容层(顶层)用短名/全路径; 容器内自身用 "@This()", 其余全路径
    [[nodiscard]] std::string zigRefExpr(const TypeMeta *Meta, const TypeMeta *SelfMeta,
                                         bool UseShortRefs, const ZigGenCtx &Ctx) const {
        if (!Meta)
            return "i64";
        const std::string ShortName = sanitizeName(Meta->Name);
        if (UseShortRefs) {
            const auto It = Ctx.TypeShortCount.find(ShortName);
            if (It != Ctx.TypeShortCount.end() && It->second == 1)
                return ShortName;
            return zigTypePath(Meta);
        }
        if (Meta == SelfMeta)
            return "@This()";
        return zigTypePath(Meta);
    }

    // ApiEntry → 容器内方法名
    [[nodiscard]] std::string innerNameOf(const ApiEntry &Entry, const std::string &TypeName) const {
        switch (Entry.Kind) {
            case ApiKind::Ctor:
                return Entry.Ctor && !Entry.Ctor->Name.empty()
                           ? "new_" + sanitizeName(Entry.Ctor->Name)
                           : "new";
            case ApiKind::FieldGet:
                return sanitizeName(Entry.Field->Name);
            case ApiKind::FieldSet:
                return "set" + capitalize(sanitizeName(Entry.Field->Name));
            case ApiKind::PropertyGet:
                return "get_" + sanitizeName(Entry.Property->Name);   // 与方法命名空间错开
            case ApiKind::PropertySet:
                return "set_" + sanitizeName(Entry.Property->Name);   // (顶层兼容名 Entity_get_health 不变)
            case ApiKind::Method:
            case ApiKind::Static:
                return Entry.Name.substr(TypeName.size() + 1);   // "Vec3_add" → "add"
            case ApiKind::OpsToString:
                return "toString";
            case ApiKind::OpsEquals:
                return "eq";
            case ApiKind::Function: {
                const std::string Prefix =
                    Entry.OwnerModule ? "fn_" + sanitizeName(Entry.OwnerModule->Name) + "_" : "fn_";
                return Entry.Name.substr(Prefix.size());
            }
            default:
                return Entry.Name;
        }
    }

    // 形状 → Zig 类型名(自身类型 → "@This()"; 兼容层用短名, 否则全路径)
    [[nodiscard]] std::string zigTypeName(uint32_t ShapeIndex, const TypeMeta *SelfMeta,
                                          bool UseShortRefs, const ZigGenCtx &Ctx) const {
        const uint32_t ValueShape = wasm::valueShape(ShapeIndex);
        const TypeShape &TypeShapeSlot = TypeRegistry::instance().shape(ValueShape);
        switch (TypeShapeSlot.Kind) {
            case ETypeKind::Bool:   return "bool";
            case ETypeKind::Int:
                switch (TypeShapeSlot.Width) {
                    case 1: return "i8"; case 2: return "i16";
                    case 4: return "i32"; default: return "i64";
                }
            case ETypeKind::UInt:
                switch (TypeShapeSlot.Width) {
                    case 1: return "u8"; case 2: return "u16";
                    case 4: return "u32"; default: return "u64";
                }
            case ETypeKind::Float:  return TypeShapeSlot.Width == 4 ? "f32" : "f64";
            case ETypeKind::Enum: {
                const TypeMeta *Meta = TypeRegistry::instance().findByHash(TypeShapeSlot.LeafHash);
                return zigRefExpr(Meta, SelfMeta, UseShortRefs, Ctx);
            }
            case ETypeKind::String:
            case ETypeKind::StringView:
            case ETypeKind::CString:
                return "[]const u8";
            default: {
                const TypeMeta *Meta = TypeRegistry::instance().findByHash(TypeShapeSlot.LeafHash);
                return Meta ? zigRefExpr(Meta, SelfMeta, UseShortRefs, Ctx) : "i64";
            }
        }
    }

    // Zig 实参表达式 → i64 槽表达式
    [[nodiscard]] std::string zigArgToSlot(uint32_t ShapeIndex, const std::string &Expr) const {
        const TypeShape &TypeShapeSlot =
            TypeRegistry::instance().shape(wasm::valueShape(ShapeIndex));
        switch (TypeShapeSlot.Kind) {
            case ETypeKind::Bool:   return "@intFromBool(" + Expr + ")";
            case ETypeKind::Int:
                return TypeShapeSlot.Width == 8 ? Expr : "@as(i64, " + Expr + ")";
            case ETypeKind::UInt:
                return TypeShapeSlot.Width == 8 ? "@bitCast(" + Expr + ")" : "@as(i64, " + Expr + ")";
            case ETypeKind::Float:
                return TypeShapeSlot.Width == 4
                           ? "@as(i64, @as(u32, @bitCast(" + Expr + ")))"
                           : "@bitCast(" + Expr + ")";
            case ETypeKind::Enum:   return "@as(i64, @intFromEnum(" + Expr + "))";
            default:                return Expr + ".handle";
        }
    }

    // i64 槽表达式 → Zig 结果表达式
    // 注: Zig 0.17 的 @truncate 只接受无符号源, 经 @as(u64, @bitCast(Value)) 中介
    [[nodiscard]] std::string zigSlotToVal(uint32_t ShapeIndex, const std::string &Expr) const {
        const TypeShape &TypeShapeSlot =
            TypeRegistry::instance().shape(wasm::valueShape(ShapeIndex));
        switch (TypeShapeSlot.Kind) {
            case ETypeKind::Bool:   return "(" + Expr + " != 0)";
            case ETypeKind::Int:
                switch (TypeShapeSlot.Width) {
                    case 1:  return "@as(i8, @bitCast(@as(u8, @truncate(@as(u64, @bitCast(" + Expr + "))))))";
                    case 2:  return "@as(i16, @bitCast(@as(u16, @truncate(@as(u64, @bitCast(" + Expr + "))))))";
                    case 4:  return "@as(i32, @bitCast(@as(u32, @truncate(@as(u64, @bitCast(" + Expr + "))))))";
                    default: return Expr;
                }
            case ETypeKind::UInt:
                switch (TypeShapeSlot.Width) {
                    case 1:  return "@as(u8, @truncate(@as(u64, @bitCast(" + Expr + "))))";
                    case 2:  return "@as(u16, @truncate(@as(u64, @bitCast(" + Expr + "))))";
                    case 4:  return "@as(u32, @truncate(@as(u64, @bitCast(" + Expr + "))))";
                    default: return "@bitCast(" + Expr + ")";
                }
            case ETypeKind::Float:
                return TypeShapeSlot.Width == 4
                           ? "@bitCast(@as(u32, @truncate(@as(u64, @bitCast(" + Expr + ")))))"
                           : "@bitCast(" + Expr + ")";
            case ETypeKind::Enum:   return "@enumFromInt(" + Expr + ")";
            default:                return ".{ .handle = " + Expr + " }";
        }
    }

    [[nodiscard]] std::string generateZigSource() {   // 非 const: 路径碰撞告警进 SkippedWarnings
        const TypeRegistry &Registry = TypeRegistry::instance();
        ZigGenCtx Ctx;
        for (const TypeMeta *Meta : Registry.allTypes()) {
            if (Meta->Kind == ETypeKind::Enum || Meta->Kind == ETypeKind::UserClass)
                ++Ctx.TypeShortCount[sanitizeName(Meta->Name)];
        }
        for (size_t ModuleIndex = 0; ModuleIndex < Registry.moduleCount(); ++ModuleIndex) {
            const ModuleMeta *Module = Registry.moduleAt(ModuleIndex);
            ++Ctx.ModShortCount[sanitizeName(Module->Name)];
        }

        std::string Source;
        auto AppendLine = [&Source](const std::string &Line) { Source += Line + "\n"; };

        AppendLine("//! Pictor host ABI bindings —— 由 WasmHostAbi::bake() 自动生成, 请勿手工修改。");
        AppendLine("//! apiId 常量与宿主烘焙顺序严格一致; 每次宿主启动会重写本文件。");
        AppendLine("const std = @import(\"std\");");
        AppendLine("");
        AppendLine("// ── 原始 C thunk (wasm import, 模块 env) ──");
        for (uint32_t Count = 0; Count <= MaxSlots; ++Count) {
            std::string Signature = "extern fn pictor_dispatch" + std::to_string(Count) + "(api: u32";
            for (uint32_t Index = 0; Index < Count; ++Index)
                Signature += ", a" + std::to_string(Index) + ": i64";
            Signature += ") i64;";
            AppendLine(Signature);
        }
        AppendLine("extern fn pictor_release(h: i64) void;");
        AppendLine("extern fn pictor_error_copy(buf: i64, cap: i64) i64;");
        AppendLine("extern fn pictor_log(addr: i64, len: i64) void;");
        AppendLine("");
        AppendLine("// ── guest 分配器(字符串返回值 / 错误拷贝缓冲; 脚本内可 reset) ──");
        AppendLine("var backing_buf: [262144]u8 = undefined;");
        AppendLine("var backing_fba = std.heap.FixedBufferAllocator.init(&backing_buf);");
        AppendLine("pub fn allocator() std.mem.Allocator { return backing_fba.allocator(); }");
        AppendLine("pub fn resetAllocator() void { backing_fba.reset(); }");
        AppendLine("");
        AppendLine("// ── 辅助 ──");
        AppendLine("pub fn log(s: []const u8) void {");
        AppendLine("    _ = pictor_log(@as(i64, @intFromPtr(s.ptr)), @as(i64, @intCast(s.len)));");
        AppendLine("}");
        AppendLine("");
        AppendLine("pub fn lastError() []const u8 {");
        AppendLine("    const n0 = pictor_error_copy(0, 0);");
        AppendLine("    if (n0 >= 0) return \"\";");
        AppendLine("    const needed: usize = @intCast(-n0);");
        AppendLine("    const buf = allocator().alloc(u8, needed) catch return \"[oom]\";");
        AppendLine("    const got = pictor_error_copy(@as(i64, @intFromPtr(buf.ptr)), @as(i64, @intCast(buf.len)));");
        AppendLine("    return buf[0..@intCast(if (got < 0) -got else got)];");
        AppendLine("}");
        AppendLine("");

        // ── 命名空间容器树(C++ namespace → Zig 结构体语义; 见设计文档"两层架构") ──
        struct Leaf {
            const TypeMeta *Meta = nullptr;
            const ModuleMeta *Module = nullptr;
            bool IsEnum = false;
            bool IsModule = false;
        };
        struct Node {
            std::map<std::string, Node> Children;
            std::unique_ptr<Leaf> Leaf;
        };
        Node Root;
        std::set<std::string> UsedPaths;
        auto InsertLeaf = [&](const std::vector<std::string> &Path, Leaf LeafInfo,
                              std::string_view Qualified) {
            std::string Key;
            for (const std::string &Segment : Path) {
                if (!Key.empty())
                    Key += ".";
                Key += Segment;
            }
            if (!UsedPaths.insert(Key).second) {
                SkippedWarnings.push_back("zig 路径碰撞: " + Key + " (" +
                                          std::string{Qualified} + "), 已跳过重复项");
                return;
            }
            Node *NodeValue = &Root;
            for (const std::string &Segment : Path)
                NodeValue = &NodeValue->Children[Segment];
            NodeValue->Leaf = std::make_unique<Leaf>(std::move(LeafInfo));
        };
        for (const TypeMeta *Meta : Registry.allTypes()) {
            if (Meta->Kind != ETypeKind::UserClass && Meta->Kind != ETypeKind::Enum)
                continue;
            auto Path = nsPathOf(Meta->Namespaces);
            Path.push_back(sanitizeName(Meta->Name));
            InsertLeaf(Path, Leaf{Meta, nullptr, Meta->Kind == ETypeKind::Enum, false},
                       Meta->Id.QualifiedName);
        }
        for (size_t ModuleIndex = 0; ModuleIndex < Registry.moduleCount(); ++ModuleIndex) {
            const ModuleMeta *Module = Registry.moduleAt(ModuleIndex);
            auto Path = nsPathOf(Module->Namespaces);
            Path.push_back(sanitizeName(Module->Name));
            std::string Qualified;
            for (const std::string &Segment : Module->Namespaces)
                Qualified += Segment + "::";
            Qualified += Module->Name;
            InsertLeaf(Path, Leaf{nullptr, Module, false, true}, Qualified);
        }

        AppendLine("// ── 命名空间容器树(C++ namespace 退化为 Zig 结构体语义) ──");
        std::function<void(const Node &, int)> EmitNode;
        EmitNode = [&](const Node &NodeValue, int Depth) {
            const std::string Ind(static_cast<size_t>(Depth) * 4, ' ');
            for (const auto &[Name, Child] : NodeValue.Children) {
                if (Child.Leaf) {
                    const Leaf &LeafInfo = *Child.Leaf;
                    if (LeafInfo.IsModule) {
                        emitModuleLeaf(Source, Ind, Name, LeafInfo.Module, Ctx);
                    } else if (LeafInfo.IsEnum) {
                        Source += Ind + "pub const " + Name + " = enum(i64) {\n";
                        for (const infra::EnumValueMeta &Enumerator : LeafInfo.Meta->Enumerators)
                            Source += Ind + "    " + sanitizeName(Enumerator.Name) + " = " +
                                 std::to_string(Enumerator.Value) + ",\n";
                        Source += Ind + "};\n";
                    } else {
                        emitTypeLeaf(Source, Ind, Name, LeafInfo.Meta, Ctx);
                    }
                } else {
                    Source += Ind + "pub const " + Name + " = struct {\n";
                    EmitNode(Child, Depth + 1);
                    Source += Ind + "};\n";
                }
            }
        };
        EmitNode(Root, 0);
        AppendLine("");

        // ── 唯一短名兼容层(重名类型/模块不生成, 请使用全路径) ──
        AppendLine("// ── 唯一短名兼容层: 短名全局唯一时生成别名与旧式包装函数 ──");
        for (const TypeMeta *Meta : Registry.allTypes()) {
            if (Meta->Kind != ETypeKind::UserClass && Meta->Kind != ETypeKind::Enum)
                continue;
            const std::string ShortName = sanitizeName(Meta->Name);
            if (Ctx.TypeShortCount[ShortName] != 1)
                continue;
            AppendLine("pub const " + ShortName + " = " + zigTypePath(Meta) + ";");
        }
        AppendLine("");
        for (const TypeMeta *Meta : Registry.allTypes()) {
            if (Meta->Kind != ETypeKind::UserClass)
                continue;
            const std::string ShortName = sanitizeName(Meta->Name);
            if (Ctx.TypeShortCount[ShortName] != 1)
                continue;
            for (const ApiEntry &Entry : Apis) {
                if (Entry.Meta != Meta || Entry.Kind == ApiKind::Global)
                    continue;
                const std::string Inner = innerNameOf(Entry, ShortName);
                emitEntryFunction(Source, Entry, Ctx, "", Entry.Name, ShortName, true, Meta,
                                  zigTypePath(Meta) + "." + Inner);
            }
        }
        for (size_t ModuleIndex = 0; ModuleIndex < Registry.moduleCount(); ++ModuleIndex) {
            const ModuleMeta *Module = Registry.moduleAt(ModuleIndex);
            const std::string ModuleShortName = sanitizeName(Module->Name);
            if (Ctx.ModShortCount[ModuleShortName] != 1)
                continue;
            for (const ApiEntry &Entry : Apis) {
                if (Entry.OwnerModule != Module)
                    continue;
                const std::string Inner = innerNameOf(Entry, "");
                emitEntryFunction(Source, Entry, Ctx, "", Entry.Name, "", true, nullptr,
                                  zigModulePath(Module) + "." + Inner);
            }
        }

        // ── 宿主注入对象(顶层: 无命名空间归属) ──
        AppendLine("");
        AppendLine("// ── 宿主注入对象 ──");
        for (const ApiEntry &Entry : Apis) {
            if (Entry.Kind != ApiKind::Global)
                continue;
            AppendLine("// " + Entry.Doc);
            AppendLine("pub const api_" + Entry.Name + ": u32 = " + std::to_string(Entry.Id) + ";");
            AppendLine("pub fn " + Entry.Name + "() " + zigTypePath(Entry.ReturnLeaf) + " {");
            AppendLine("    return .{ .handle = pictor_dispatch0(api_" + Entry.Name + ") };");
            AppendLine("}");
            AppendLine("");
        }
        return Source;
    }

    // ── 生成辅助: 单个 API 的函数体(容器内直调 / 顶层兼容转发) ──
    void emitEntryFunction(std::string &Source, const ApiEntry &Entry, const ZigGenCtx &Ctx,
                           const std::string &Ind, const std::string &FnName,
                           const std::string &SelfTyExpr, bool UseShortRefs,
                           const TypeMeta *SelfMeta, const std::string &ForwardPrefix) const {
        std::vector<std::pair<std::string, std::string>> ParamList;
        size_t ParamIndex = 0;
        if (Entry.HasSelf) {
            ParamList.emplace_back("self", SelfTyExpr);
            ++ParamIndex;   // 参数编号与槽位编号一致(self 占 0 号)
        }
        for (const SlotPlan &Plan : Entry.Slots) {
            if (Plan.Kind == 'B')
                continue;
            ParamList.emplace_back("p" + std::to_string(ParamIndex++),
                                   zigTypeName(Plan.Shape, SelfMeta, UseShortRefs, Ctx));
        }
        std::string Params;
        for (size_t I = 0; I < ParamList.size(); ++I)
            Params += (I ? ", " : "") + ParamList[I].first + ": " + ParamList[I].second;

        std::string ReturnType = "void";
        if (Entry.Return == ReturnKind::Scalar)
            ReturnType = zigTypeName(Entry.ReturnShape, SelfMeta, UseShortRefs, Ctx);
        else if (Entry.Return == ReturnKind::Handle)
            ReturnType = zigRefExpr(Entry.ReturnLeaf, SelfMeta, UseShortRefs, Ctx);
        else if (Entry.Return == ReturnKind::String)
            ReturnType = "[]const u8";

        Source += Ind + "pub fn " + FnName + "(" + Params + ") " + ReturnType + " {\n";

        std::string Args;
        for (size_t I = 0; I < ParamList.size(); ++I)
            Args += (I ? ", " : "") + ParamList[I].first;

        if (!ForwardPrefix.empty()) {
            // 兼容层: 一行转发到容器内实现(ForwardPrefix = 完整目标路径, 已含内名)
            if (Entry.Return == ReturnKind::Void)
                Source += Ind + "    _ = " + ForwardPrefix + "(" + Args + ");\n";
            else
                Source += Ind + "    return " + ForwardPrefix + "(" + Args + ");\n";
            Source += Ind + "}\n";
        } else {
            // 容器内直调: 槽位表达式 + 分派
            std::vector<std::string> SlotExpressions;
            size_t SlotParamIndex = 0;
            if (Entry.HasSelf) {
                SlotExpressions.push_back("self.handle");
                ++SlotParamIndex;
            }
            for (const SlotPlan &Plan : Entry.Slots) {
                if (Plan.Kind == 'B')
                    continue;
                const std::string Expr = "p" + std::to_string(SlotParamIndex++);
                if (Plan.Kind == 'S') {
                    SlotExpressions.push_back("@as(i64, @intFromPtr(" + Expr + ".ptr))");
                    SlotExpressions.push_back("@as(i64, @intCast(" + Expr + ".len))");
                } else {
                    SlotExpressions.push_back(zigArgToSlot(Plan.Shape, Expr));
                }
            }
            std::string CallHeader = "pictor_dispatch" +
                std::to_string(SlotExpressions.size() + (Entry.Return == ReturnKind::String ? 2 : 0)) +
                "(api_" + FnName;
            for (const std::string &SlotValue : SlotExpressions)
                CallHeader += ", " + SlotValue;

            if (Entry.Return == ReturnKind::String) {
                // 两段式: 第一次 buf=0,cap=0 查长度; 第二次写入
                Source += Ind + "    const n0 = " + CallHeader + ", 0, 0);\n";
                Source += Ind + "    if (n0 >= 0) return \"\";\n";
                Source += Ind + "    const needed: usize = @intCast(-n0);\n";
                Source += Ind + "    const buf = allocator().alloc(u8, needed) catch @panic(\"pictor: allocator exhausted\");\n";
                Source += Ind + "    const got = " + CallHeader + ", @as(i64, @intFromPtr(buf.ptr)), @as(i64, @intCast(buf.len)));\n";
                Source += Ind + "    return buf[0..@intCast(if (got < 0) -got else got)];\n";
            } else if (Entry.Return == ReturnKind::Void) {
                Source += Ind + "    _ = " + CallHeader + ");\n";
            } else if (Entry.Return == ReturnKind::Scalar) {
                Source += Ind + "    return " + zigSlotToVal(Entry.ReturnShape, CallHeader + ")") + ";\n";
            } else {
                Source += Ind + "    return " + zigSlotToVal(Entry.ReturnShape, CallHeader + ")") + ";\n";
            }
            Source += Ind + "}\n";
        }

        // 默认参数重载: 反射 DefaultLiteral → _default 版本(仅标量默认值)
        if (Entry.Method && !Entry.Method->Params.empty() &&
            Entry.Method->Params.back().HasDefault && !ParamList.empty()) {
            const infra::ParamMeta &LastParam = Entry.Method->Params.back();
            const TypeShape &DefaultShape =
                TypeRegistry::instance().shape(wasm::valueShape(LastParam.Shape));
            std::string DefaultExpr;
            const bool ScalarDefault =
                DefaultShape.Kind == ETypeKind::Bool || DefaultShape.Kind == ETypeKind::Int ||
                DefaultShape.Kind == ETypeKind::UInt || DefaultShape.Kind == ETypeKind::Float ||
                DefaultShape.Kind == ETypeKind::Enum;
            if (ScalarDefault) {
                if (const int64_t *IntLiteral =
                        std::get_if<int64_t>(&LastParam.DefaultLiteral)) {
                    DefaultExpr = DefaultShape.Kind == ETypeKind::Enum
                              ? "@enumFromInt(" + std::to_string(*IntLiteral) + ")"
                              : std::to_string(*IntLiteral);
                } else if (const double *DoubleLiteral =
                               std::get_if<double>(&LastParam.DefaultLiteral)) {
                    DefaultExpr = std::to_string(*DoubleLiteral);
                } else if (const bool *BoolLiteral =
                               std::get_if<bool>(&LastParam.DefaultLiteral)) {
                    DefaultExpr = *BoolLiteral ? "true" : "false";
                }
            }
            if (!DefaultExpr.empty() && !ParamList.empty()) {
                std::string DefaultParams;
                for (size_t I = 0; I + 1 < ParamList.size(); ++I)
                    DefaultParams += (I ? ", " : "") + ParamList[I].first + ": " +
                               ParamList[I].second;
                Source += Ind + "pub fn " + FnName + "_default(" + DefaultParams + ") " + ReturnType + " {\n";
                std::string ForwardArgs;
                for (size_t I = 0; I + 1 < ParamList.size(); ++I)
                    ForwardArgs += (I ? ", " : "") + ParamList[I].first;
                Source += Ind + "    return " + FnName + "(" + ForwardArgs +
                     (ForwardArgs.empty() ? "" : ", ") + DefaultExpr + ");\n";
                Source += Ind + "}\n";
            }
        }
    }

    // 类型叶子: struct { handle, release, api 常量, 方法 }
    void emitTypeLeaf(std::string &Source, const std::string &Ind, const std::string &Name,
                      const TypeMeta *Meta, const ZigGenCtx &Ctx) const {
        const std::string TypeName = sanitizeName(Meta->Name);
        Source += Ind + "pub const " + Name + " = struct {\n";
        Source += Ind + "    handle: i64,\n";
        Source += Ind + "\n";
        Source += Ind + "    /// 释放句柄(owned: 析构宿主对象; borrow: 释放保活锚)\n";
        Source += Ind + "    pub fn release(self: *@This()) void {\n";
        Source += Ind + "        if (self.handle != 0) {\n";
        Source += Ind + "            pictor_release(self.handle);\n";
        Source += Ind + "            self.handle = 0;\n";
        Source += Ind + "        }\n";
        Source += Ind + "    }\n";
        for (const ApiEntry &Entry : Apis) {
            if (Entry.Meta != Meta || Entry.Kind == ApiKind::Global)
                continue;
            const std::string Inner = innerNameOf(Entry, TypeName);
            Source += Ind + "\n";
            Source += Ind + "    // " + Entry.Doc + "\n";
            Source += Ind + "    pub const api_" + Inner + ": u32 = " + std::to_string(Entry.Id) + ";\n";
            emitEntryFunction(Source, Entry, Ctx, Ind + "    ", Inner, "@This()", false, Meta, "");
        }
        Source += Ind + "};\n";
    }

    // 模块叶子: struct { api 常量, 自由函数 }
    void emitModuleLeaf(std::string &Source, const std::string &Ind, const std::string &Name,
                        const ModuleMeta *Module, const ZigGenCtx &Ctx) const {
        Source += Ind + "pub const " + Name + " = struct {\n";
        for (const ApiEntry &Entry : Apis) {
            if (Entry.OwnerModule != Module)
                continue;
            const std::string Inner = innerNameOf(Entry, "");
            Source += Ind + "\n";
            Source += Ind + "    // " + Entry.Doc + "\n";
            Source += Ind + "    pub const api_" + Inner + ": u32 = " + std::to_string(Entry.Id) + ";\n";
            emitEntryFunction(Source, Entry, Ctx, Ind + "    ", Inner, "", false, nullptr, "");
        }
        Source += Ind + "};\n";
    }

    [[nodiscard]] static std::string capitalize(std::string_view Name) {
        std::string Out{Name};
        if (!Out.empty() && Out[0] >= 'a' && Out[0] <= 'z')
            Out[0] = static_cast<char>(Out[0] - 'a' + 'A');
        return Out;
    }

    [[nodiscard]] static bool isZigReserved(std::string_view Name) {
        static const std::set<std::string_view> Reserved = {
            "std", "error", "fn", "type", "test", "const", "var", "if", "else",
            "while", "for", "switch", "return", "struct", "enum", "union", "try",
            "catch", "async", "await", "suspend", "resume", "void", "bool", "true",
            "false", "null", "undefined", "unreachable", "noreturn", "comptime",
            "pub", "extern", "export", "inline", "noinline", "packed", "addrspace",
            "align", "callconv", "linksection", "allowzero", "volatile", "anytype",
            "anyframe", "orelse", "usingnamespace", "defer", "errdefer", "and", "or",
            "asm", "noalias", "threadlocal"};
        return Reserved.contains(Name);
    }

    [[nodiscard]] static std::string sanitizeName(std::string_view Name) {
        std::string Out;
        Out.reserve(Name.size());
        for (char Character : Name) {
            const bool Ok = (Character >= 'a' && Character <= 'z') || (Character >= 'A' && Character <= 'Z') ||
                            (Character >= '0' && Character <= '9') || Character == '_';
            Out += Ok ? Character : '_';
        }
        if (isZigReserved(Out))
            Out += "_";   // Zig 关键字/保留字(name "error" → "error_")
        return Out;
    }

    // ── 状态 ──
    std::vector<ApiEntry> Apis;
    std::vector<GlobalSlot> Globals;
    HandleTable Handles;
    std::vector<NativeSymbol> Symbols;
    std::deque<std::string> Signatures;   // deque: push 后 c_str() 稳定(NativeSymbol 持有指针)
    std::vector<std::string> SkippedWarnings;
    std::string ZigSource;
    std::string LastError;
};

// ───────────────────────── extern "C" thunk 集 ─────────────────────────
// (WAMR 以符号名注册, 必须 C 链接; 全部异常已在 dispatch 内捕获)

extern "C" uint64_t pictor_dispatch0(wasm_exec_env_t ExecEnv, uint32_t ApiId) {
    return WasmHostAbi::current().dispatch(ExecEnv, ApiId, nullptr, 0);
}
extern "C" uint64_t pictor_dispatch1(wasm_exec_env_t ExecEnv, uint32_t ApiId, uint64_t Slot0) {
    const uint64_t Slots[] = {Slot0};
    return WasmHostAbi::current().dispatch(ExecEnv, ApiId, Slots, 1);
}
extern "C" uint64_t pictor_dispatch2(wasm_exec_env_t ExecEnv, uint32_t ApiId, uint64_t Slot0,
                                     uint64_t Slot1) {
    const uint64_t Slots[] = {Slot0, Slot1};
    return WasmHostAbi::current().dispatch(ExecEnv, ApiId, Slots, 2);
}
extern "C" uint64_t pictor_dispatch3(wasm_exec_env_t ExecEnv, uint32_t ApiId, uint64_t Slot0,
                                     uint64_t Slot1, uint64_t Slot2) {
    const uint64_t Slots[] = {Slot0, Slot1, Slot2};
    return WasmHostAbi::current().dispatch(ExecEnv, ApiId, Slots, 3);
}
extern "C" uint64_t pictor_dispatch4(wasm_exec_env_t ExecEnv, uint32_t ApiId, uint64_t Slot0,
                                     uint64_t Slot1, uint64_t Slot2, uint64_t Slot3) {
    const uint64_t Slots[] = {Slot0, Slot1, Slot2, Slot3};
    return WasmHostAbi::current().dispatch(ExecEnv, ApiId, Slots, 4);
}
extern "C" uint64_t pictor_dispatch5(wasm_exec_env_t ExecEnv, uint32_t ApiId, uint64_t Slot0,
                                     uint64_t Slot1, uint64_t Slot2, uint64_t Slot3,
                                     uint64_t Slot4) {
    const uint64_t Slots[] = {Slot0, Slot1, Slot2, Slot3, Slot4};
    return WasmHostAbi::current().dispatch(ExecEnv, ApiId, Slots, 5);
}
extern "C" uint64_t pictor_dispatch6(wasm_exec_env_t ExecEnv, uint32_t ApiId, uint64_t Slot0,
                                     uint64_t Slot1, uint64_t Slot2, uint64_t Slot3,
                                     uint64_t Slot4, uint64_t Slot5) {
    const uint64_t Slots[] = {Slot0, Slot1, Slot2, Slot3, Slot4, Slot5};
    return WasmHostAbi::current().dispatch(ExecEnv, ApiId, Slots, 6);
}
extern "C" uint64_t pictor_dispatch7(wasm_exec_env_t ExecEnv, uint32_t ApiId, uint64_t Slot0,
                                     uint64_t Slot1, uint64_t Slot2, uint64_t Slot3,
                                     uint64_t Slot4, uint64_t Slot5, uint64_t Slot6) {
    const uint64_t Slots[] = {Slot0, Slot1, Slot2, Slot3, Slot4, Slot5, Slot6};
    return WasmHostAbi::current().dispatch(ExecEnv, ApiId, Slots, 7);
}
extern "C" uint64_t pictor_dispatch8(wasm_exec_env_t ExecEnv, uint32_t ApiId, uint64_t Slot0,
                                     uint64_t Slot1, uint64_t Slot2, uint64_t Slot3,
                                     uint64_t Slot4, uint64_t Slot5, uint64_t Slot6,
                                     uint64_t Slot7) {
    const uint64_t Slots[] = {Slot0, Slot1, Slot2, Slot3, Slot4, Slot5, Slot6, Slot7};
    return WasmHostAbi::current().dispatch(ExecEnv, ApiId, Slots, 8);
}
extern "C" void pictor_release(wasm_exec_env_t, uint64_t Handle) {
    WasmHostAbi::current().releaseHandle(Handle);
}
extern "C" uint64_t pictor_error_copy(wasm_exec_env_t ExecEnv, uint64_t Addr, uint64_t Cap) {
    WasmHostAbi &Abi = WasmHostAbi::current();
    wasm_module_inst_t Instance = wasm_runtime_get_module_inst(ExecEnv);
    const std::string &Error = Abi.lastError();
    if (Addr == 0 || Cap == 0)
        return static_cast<uint64_t>(-static_cast<int64_t>(Error.size()));
    if (!wasm_runtime_validate_app_addr(Instance, Addr, Cap))
        return 0;
    char *Buffer = static_cast<char *>(wasm_runtime_addr_app_to_native(Instance, Addr));
    const size_t Copied = std::min<size_t>(static_cast<size_t>(Cap), Error.size());
    std::memcpy(Buffer, Error.data(), Copied);
    return static_cast<uint64_t>(Copied);
}
extern "C" void pictor_log(wasm_exec_env_t ExecEnv, uint64_t Addr, uint64_t Len) {
    wasm_module_inst_t Instance = wasm_runtime_get_module_inst(ExecEnv);
    if (Len > (1u << 20)) {
        std::printf("[zig] <log too long>\n");
        return;
    }
    if (Len > 0 &&
        (!wasm_runtime_validate_app_addr(Instance, Addr, Len) ||
         !wasm_runtime_addr_app_to_native(Instance, Addr))) {
        std::printf("[zig] <bad log pointer>\n");
        return;
    }
    const char *Data =
        Len == 0 ? "" : static_cast<const char *>(wasm_runtime_addr_app_to_native(Instance, Addr));
    std::fwrite(Data, 1, static_cast<size_t>(Len), stdout);
    std::fputc('\n', stdout);
}

} // namespace infra

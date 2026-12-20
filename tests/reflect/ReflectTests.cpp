// ReflectTests.cpp — infra::reflect 重写版契约测试。
//
// 覆盖: 身份/形状驻留/字段偏移与访问器/方法 Invoker/构造器/枚举/模块与
// 自由函数/重载组/默认参数/ValueBox 生命周期(含 move-only 与借用锚)/
// serde 形状驱动往返(含基类链)/校验诊断。

#include <cmath>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <infra/reflect/Reflect.hpp>
#include <infra/serde/SerdeReflect.hpp>

#include "TestHarness.hpp"

using namespace infra;

// ========================= 被测类型(宏注册) =========================

namespace testmath {

struct Vec2 {
    double X = 0;
    double Y = 0;

    Vec2() = default;
    Vec2(double XV, double YV) : X(XV), Y(YV) {
    }

    Vec2 add(const Vec2 &Other) const {
        return Vec2{X + Other.X, Y + Other.Y};
    }
    double dot(const Vec2 &Other) const {
        return X * Other.X + Y * Other.Y;
    }
    double length() const {
        return std::sqrt(X * X + Y * Y);
    }
    void setLength(double L) {
        const double S = std::sqrt(X * X + Y * Y);
        if (S > 0) {
            X *= L / S;
            Y *= L / S;
        }
    }
    bool operator==(const Vec2 &) const = default;

    REFLECT_EXPORT(testmath::Vec2, ::infra::ReflectNullBase, "test.math",
                   (::infra::attrName("Vec")))
    REFLECT_MEMBERS(
        (REFLECT_CTOR((double, double), "fromXY", (::infra::attrCtor("fromXY")))),
        (REFLECT_METHOD("add", &testmath::Vec2::add, (::infra::attrPriority(100)))),
        (REFLECT_METHOD("dot", &testmath::Vec2::dot, ())),
        (REFLECT_METHOD("length", &testmath::Vec2::length, ())),
        (REFLECT_METHOD("setLength", &testmath::Vec2::setLength, ())),
        (REFLECT_FIELD("x", &testmath::Vec2::X, ())),
        (REFLECT_FIELD("y", &testmath::Vec2::Y, (::infra::attrReadonly()))),
        (REFLECT_PROPERTY("lengthProp", "length", "setLength", ()))
    )
};

struct Named {
    std::string BaseName;

    bool operator==(const Named &) const = default;

    REFLECT_EXPORT(testmath::Named, ::infra::ReflectNullBase, "test.base", ())
    REFLECT_MEMBERS(
        (REFLECT_FIELD("baseName", &testmath::Named::BaseName, ()))
    )
};

struct Derived : Named {
    int32_t Level = 0;

    bool operator==(const Derived &) const = default;

    REFLECT_EXPORT(testmath::Derived, testmath::Named, "test.derived", ())
    REFLECT_MEMBERS(
        (REFLECT_FIELD("level", &testmath::Derived::Level, ()))
    )
};

enum class EKind : int32_t { A = 0, B = 1, C = 2 };

REFLECT_ENUM(testmath::EKind, int32_t, "test.enum", (),
    (A, 0), (B, 1), (C, 2))

struct Config {
    std::string Title;
    double Scale = 0;
    std::vector<double> Data;
    EKind Kind = EKind::A;
    Vec2 Pos;

    bool operator==(const Config &) const = default;

    REFLECT_EXPORT(testmath::Config, ::infra::ReflectNullBase, "test.config", ())
    REFLECT_MEMBERS(
        (REFLECT_FIELD("title", &testmath::Config::Title, ())),
        (REFLECT_FIELD("scale", &testmath::Config::Scale, ())),
        (REFLECT_FIELD("data", &testmath::Config::Data, ())),
        (REFLECT_FIELD("kind", &testmath::Config::Kind, ())),
        (REFLECT_FIELD("pos", &testmath::Config::Pos, ()))
    )
};

struct MultiOver {
    std::string Label;
    int32_t Value = 0;

    void set(double V) {
        Value = static_cast<int32_t>(V);
    }
    void set(const char *L) {
        Label = L;
    }

    REFLECT_EXPORT(testmath::MultiOver, ::infra::ReflectNullBase, "test.overload", ())
    REFLECT_MEMBERS(
        (REFLECT_METHOD("set",
            static_cast<void (testmath::MultiOver::*)(double)>(&testmath::MultiOver::set), ())),
        (REFLECT_METHOD("set",
            static_cast<void (testmath::MultiOver::*)(const char *)>(&testmath::MultiOver::set), ()))
    )
};

struct Player {
    int32_t Hp = 0;

    void heal(int32_t Amount) {
        Hp += Amount;
    }

    REFLECT_EXPORT(testmath::Player, ::infra::ReflectNullBase, "test.player", ())
    REFLECT_MEMBERS(
        (REFLECT_METHOD("heal", &testmath::Player::heal, (REFLECT_DEFAULT(10))))
    )
};

double clampValue(double V, double Lo, double Hi) {
    return V < Lo ? Lo : (V > Hi ? Hi : V);
}

Vec2 scaleVec(Vec2 V, double S) {
    return Vec2{V.X * S, V.Y * S};
}

} // namespace testmath

REFLECT_MODULE(GTestMathModule, "test.functions", (),
    (REFLECT_FUNCTION("clamp", &testmath::clampValue, ())),
    (REFLECT_FUNCTION("scale", &testmath::scaleVec, ())))

// ========================= 辅助 =========================

namespace {

const TypeMeta *vec2Meta() {
    return metaOf<testmath::Vec2>();
}

ValueRef borrowRef(const TypeMeta *Meta, void *Data, bool IsConst = false) {
    return ValueBox::borrow(Meta, Data, IsConst).ref();
}

} // namespace

// ========================= 用例 =========================

TEST_CASE(TypeIdentity) {
    const std::string_view Name = impl::qualifiedNameOf<testmath::Vec2>();
    CHECK(Name.ends_with("Vec2"));
    CHECK(typeHashOf<testmath::Vec2>() != 0);
    const TypeMeta *Meta = vec2Meta();
    REQUIRE(Meta != nullptr);
    CHECK_EQ(Meta->Name, std::string("Vec2"));
    CHECK(Meta->Attributes.has("name"));
    const auto NameAttr = Meta->Attributes.get<std::string>("name");
    REQUIRE(NameAttr.has_value());
    CHECK_EQ(*NameAttr, std::string("Vec"));
    CHECK_EQ(Meta->Size, sizeof(testmath::Vec2));
    CHECK_EQ(Meta->Alignment, alignof(testmath::Vec2));
    CHECK(TypeRegistry::instance().findByName(impl::qualifiedNameOf<testmath::Vec2>()) == Meta);
}

TEST_CASE(ShapeIntern) {
    const uint32_t RefShape =
        TypeRegistry::instance().internShape(impl::GShapeNodeOf<const testmath::Vec2 &>);
    const TypeShape &Slot = TypeRegistry::instance().shape(RefShape);
    CHECK_EQ(Slot.Kind, ETypeKind::Reference);
    CHECK(Slot.IsConst);
    REQUIRE(Slot.Pointee != GNoShape);
    const TypeShape &Leaf = TypeRegistry::instance().shape(Slot.Pointee);
    CHECK_EQ(Leaf.Kind, ETypeKind::UserClass);
    CHECK_EQ(Leaf.LeafHash, typeHashOf<testmath::Vec2>());
    // 驻留幂等: 同一形状只驻留一次
    const uint32_t Again =
        TypeRegistry::instance().internShape(impl::GShapeNodeOf<const testmath::Vec2 &>);
    CHECK_EQ(Again, RefShape);
}

TEST_CASE(FieldsAndAccessors) {
    const TypeMeta *Meta = vec2Meta();
    REQUIRE(Meta != nullptr);
    REQUIRE(Meta->Fields.size() >= 2);
    const FieldMeta *X = nullptr;
    const FieldMeta *Y = nullptr;
    for (const FieldMeta &Field : Meta->Fields) {
        if (Field.Name == "x") {
            X = &Field;
        }
        if (Field.Name == "y") {
            Y = &Field;
        }
    }
    REQUIRE(X != nullptr);
    REQUIRE(Y != nullptr);
    CHECK_EQ(X->Offset, offsetof(testmath::Vec2, X));
    CHECK_EQ(Y->Offset, offsetof(testmath::Vec2, Y));
    CHECK(Y->Attributes.has("readonly"));

    testmath::Vec2 V{1.5, 2.5};
    ValueBox Out;
    X->Access.Get(&V, Out);
    CHECK_EQ(*static_cast<const double *>(Out.raw()), 1.5);

    const double NewX = 9.0;
    ValueBox Trivial = ValueBox::trivialCopy(&NewX, sizeof(double));
    ValueRef NewXRef = Trivial.ref();
    X->Access.Set(&V, NewXRef);
    CHECK_EQ(V.X, 9.0);
    CHECK_EQ(V.Y, 2.5);
}

TEST_CASE(MethodInvoke) {
    const TypeMeta *Meta = vec2Meta();
    REQUIRE(Meta != nullptr);
    const OverloadGroup *AddGroup = nullptr;
    for (const OverloadGroup &Group : Meta->Methods) {
        if (Group.Name == "add") {
            AddGroup = &Group;
        }
    }
    REQUIRE(AddGroup != nullptr);
    REQUIRE(!AddGroup->Overloads.empty());
    CHECK_EQ(AddGroup->Overloads[0].Priority, 100);

    testmath::Vec2 A{1.0, 2.0};
    testmath::Vec2 B{3.0, 4.0};
    // 成员方法: Self 经 Frame.Self, 参数只放形参(add 有 1 个形参)
    std::vector<ValueRef> Args{borrowRef(Meta, &B, true)};
    ScratchFrame Scratch;
    ValueBox Result;
    CallFrame Frame;
    Frame.Self = &A;
    Frame.Args = Args;
    Frame.Result = &Result;
    Frame.Scratch = &Scratch;
    AddGroup->Overloads[0].Invoke(Frame);
    REQUIRE(Result.hasValue());
    CHECK_EQ(static_cast<const testmath::Vec2 *>(Result.raw())->X, 4.0);
    CHECK_EQ(static_cast<const testmath::Vec2 *>(Result.raw())->Y, 6.0);
    Scratch.clear();
}

TEST_CASE(CtorInvoke) {
    const TypeMeta *Meta = vec2Meta();
    REQUIRE(Meta != nullptr);
    REQUIRE(Meta->Constructors.size() == 1);
    CHECK_EQ(Meta->Constructors[0].Name, std::string("fromXY"));

    alignas(testmath::Vec2) std::byte Raw[sizeof(testmath::Vec2)];
    const double X = 7.0;
    const double Y = 8.0;
    ValueBox BX = ValueBox::trivialCopy(&X, sizeof(double));
    ValueBox BY = ValueBox::trivialCopy(&Y, sizeof(double));
    std::vector<ValueRef> Args{BX.ref(), BY.ref()};
    ScratchFrame Scratch;
    CallFrame Frame;
    Frame.Self = Raw;
    Frame.Args = Args;
    Frame.Scratch = &Scratch;
    Meta->Constructors[0].Invoke(Frame);
    const auto *V = reinterpret_cast<const testmath::Vec2 *>(Raw);
    CHECK_EQ(V->X, 7.0);
    CHECK_EQ(V->Y, 8.0);
}

TEST_CASE(EnumMeta) {
    const TypeMeta *Meta = metaOf<testmath::EKind>();
    REQUIRE(Meta != nullptr);
    CHECK_EQ(Meta->Kind, ETypeKind::Enum);
    REQUIRE(Meta->Enumerators.size() == 3);
    CHECK_EQ(Meta->Enumerators[0].Name, std::string("A"));
    CHECK_EQ(Meta->Enumerators[1].Value, 1);
    testmath::EKind Kind = testmath::EKind::C;
    CHECK_EQ(Meta->Ops.ToUnderlying(&Kind), 2);
    testmath::EKind Target = testmath::EKind::A;
    CHECK(Meta->Ops.FromUnderlying(&Target, 1));
    CHECK(Target == testmath::EKind::B);
}

TEST_CASE(OverloadGroup) {
    const TypeMeta *Meta = metaOf<testmath::MultiOver>();
    REQUIRE(Meta != nullptr);
    REQUIRE(Meta->Methods.size() == 1);
    CHECK_EQ(Meta->Methods[0].Name, std::string("set"));
    CHECK_EQ(Meta->Methods[0].Overloads.size(), size_t(2));
    CHECK(Meta->ValidationErrors.empty());
}

TEST_CASE(DefaultParameter) {
    const TypeMeta *Meta = metaOf<testmath::Player>();
    REQUIRE(Meta != nullptr);
    REQUIRE(!Meta->Methods.empty());
    const MethodMeta &Heal = Meta->Methods[0].Overloads[0];
    CHECK_EQ(Heal.MinArity, uint32_t(0));
    CHECK_EQ(Heal.MaxArity, uint32_t(1));
    REQUIRE(Heal.Params[0].HasDefault);
    REQUIRE(std::holds_alternative<int64_t>(Heal.Params[0].DefaultLiteral));
    CHECK_EQ(std::get<int64_t>(Heal.Params[0].DefaultLiteral), int64_t(10));
}

TEST_CASE(ModuleAndFreeFunction) {
    const ModuleMeta *Module = TypeRegistry::instance().findModule("test.functions");
    REQUIRE(Module != nullptr);
    REQUIRE(Module->Functions.size() == 2);
    size_t ClampIndex = GNoIndex;
    size_t ScaleIndex = GNoIndex;
    for (size_t Index = 0; Index < Module->Functions.size(); ++Index) {
        if (Module->Functions[Index].Name == "clamp") {
            ClampIndex = Index;
        }
        if (Module->Functions[Index].Name == "scale") {
            ScaleIndex = Index;
        }
    }
    REQUIRE(ClampIndex != GNoIndex);
    REQUIRE(ScaleIndex != GNoIndex);

    // clamp(5, 0, 10) → 5(标量路径)
    const double V = 5.0, Lo = 0.0, Hi = 10.0;
    ValueBox BV = ValueBox::trivialCopy(&V, sizeof(double));
    ValueBox BL = ValueBox::trivialCopy(&Lo, sizeof(double));
    ValueBox BH = ValueBox::trivialCopy(&Hi, sizeof(double));
    std::vector<ValueRef> Args{BV.ref(), BL.ref(), BH.ref()};
    ScratchFrame Scratch;
    ValueBox Result;
    CallFrame Frame;
    Frame.Args = Args;
    Frame.Result = &Result;
    Frame.Scratch = &Scratch;
    Module->Functions[ClampIndex].Overloads[0].Invoke(Frame);
    REQUIRE(Result.hasValue());
    CHECK_EQ(*static_cast<const double *>(Result.raw()), 5.0);
    Scratch.clear();

    // scale(Vec2{2, 3}, 2) → Vec2{4, 6}(类值参数走 ScratchFrame 拷贝)
    testmath::Vec2 SV{2.0, 3.0};
    const double S = 2.0;
    ValueBox BS = ValueBox::trivialCopy(&S, sizeof(double));
    std::vector<ValueRef> ScaleArgs{borrowRef(metaOf<testmath::Vec2>(), &SV, true), BS.ref()};
    ValueBox ScaleResult;
    CallFrame ScaleFrame;
    ScaleFrame.Args = ScaleArgs;
    ScaleFrame.Result = &ScaleResult;
    ScaleFrame.Scratch = &Scratch;
    Module->Functions[ScaleIndex].Overloads[0].Invoke(ScaleFrame);
    REQUIRE(ScaleResult.hasValue());
    CHECK_EQ(static_cast<const testmath::Vec2 *>(ScaleResult.raw())->X, 4.0);
    CHECK_EQ(static_cast<const testmath::Vec2 *>(ScaleResult.raw())->Y, 6.0);
    Scratch.clear();
}

TEST_CASE(PropertyMeta) {
    const TypeMeta *Meta = vec2Meta();
    REQUIRE(Meta != nullptr);
    REQUIRE(Meta->Properties.size() == 1);
    const PropertyMeta &Property = Meta->Properties[0];
    CHECK_EQ(Property.Name, std::string("lengthProp"));
    CHECK(Property.GetterGroup != GNoIndex);
    CHECK(Property.HasSetter);
    CHECK_EQ(Meta->Methods[Property.GetterGroup].Name, std::string("length"));
    CHECK_EQ(Meta->Methods[Property.SetterGroup].Name, std::string("setLength"));
}

TEST_CASE(ValueBoxLifecycle) {
    const TypeMeta *Meta = vec2Meta();
    REQUIRE(Meta != nullptr);

    testmath::Vec2 Source{1.0, 2.0};
    ValueBox Copy = ValueBox::copyFrom(Meta, &Source);
    CHECK(Copy.hasValue());
    CHECK_EQ(static_cast<const testmath::Vec2 *>(Copy.raw())->X, 1.0);
    ValueBox Copy2 = Copy;   // 拷贝构造
    CHECK_EQ(static_cast<const testmath::Vec2 *>(Copy2.raw())->Y, 2.0);
    ValueBox Moved = std::move(Copy2);
    CHECK(Moved.hasValue());
    CHECK(!Copy2.hasValue());
    Copy2 = Moved;           // 拷贝赋值
    CHECK_EQ(static_cast<const testmath::Vec2 *>(Copy2.raw())->X, 1.0);

    // 借用锚: 拷贝借用共享锚, 复位后 owner 引用回落
    auto Anchor = std::make_shared<int>(7);
    testmath::Vec2 Target{5.0, 6.0};
    ValueBox Borrowed = ValueBox::borrow(Meta, &Target, true, Anchor);
    CHECK_EQ(Anchor.use_count(), 2);
    ValueBox Borrowed2 = Borrowed;
    CHECK_EQ(Anchor.use_count(), 3);
    CHECK_EQ(static_cast<const testmath::Vec2 *>(Borrowed2.raw())->X, 5.0);
    Borrowed.reset();
    Borrowed2.reset();
    CHECK_EQ(Anchor.use_count(), 1);

    // 值语义比较(operator== 经 ops)
    testmath::Vec2 Equal{1.0, 2.0};
    CHECK(Meta->Ops.Equals(Copy.raw(), &Equal));
}

TEST_CASE(ValueBoxMoveOnly) {
    // move-only 类型: 手动注册(无宏), 验证移动 + 析构
    TypeMeta Meta;
    Meta.Id = typeIdOf<std::unique_ptr<int>>("test.move");
    Meta.Name = "unique_ptr<int>";
    Meta.Kind = ETypeKind::UserClass;
    Meta.Size = sizeof(std::unique_ptr<int>);
    Meta.Alignment = alignof(std::unique_ptr<int>);
    Meta.Traits = computeTraits<std::unique_ptr<int>>();
    Meta.Ops = makeTypeOps<std::unique_ptr<int>>();
    TypeMeta *Shell = TypeRegistry::instance().declare(Meta.Id);
    TypeRegistry::instance().define(Shell, std::move(Meta));
    TypeRegistry::instance().resolve();

    const TypeMeta *PtrMeta = metaOf<std::unique_ptr<int>>();
    REQUIRE(PtrMeta != nullptr);
    auto Source = std::make_unique<int>(42);
    ValueBox Box = ValueBox::moveFrom(PtrMeta, &Source);
    CHECK(!Source);   // 已被移动
    CHECK_EQ(**static_cast<std::unique_ptr<int> *>(Box.raw()), 42);
    Box.reset();      // 析构持有的 unique_ptr(不泄漏, 内存交给运行时)
}

TEST_CASE(SerdeReflectRoundtrip) {
    testmath::Config Config;
    Config.Title = "demo";
    Config.Scale = 2.5;
    Config.Data = {1.0, 2.0, 3.0};
    Config.Kind = testmath::EKind::C;
    Config.Pos = testmath::Vec2{4.0, 5.0};

    const SerdeADT Adt = toAdt(Config);
    REQUIRE(Adt.isObject());
    CHECK(Adt.find("title") != nullptr);
    CHECK(Adt.find("scale") != nullptr);
    CHECK(Adt.find("data") != nullptr);
    CHECK(Adt.find("kind") != nullptr);
    CHECK(Adt.find("pos") != nullptr);
    CHECK(Adt.find("pos")->isObject());

    const auto Result = fromAdt<testmath::Config>(Adt);
    REQUIRE(Result.has_value());
    CHECK(Result.value() == Config);

    // 枚举独立往返: 底层整型
    const SerdeADT KindAdt = toAdt(testmath::EKind::B);
    REQUIRE(KindAdt.isInt());
    CHECK_EQ(KindAdt.asInt(), int64_t(1));
    const auto KindBack = fromAdt<testmath::EKind>(KindAdt);
    REQUIRE(KindBack.has_value());
    CHECK(KindBack.value() == testmath::EKind::B);

    // 基类链: Derived 序列化含基类字段
    testmath::Derived Derived;
    Derived.BaseName = "root";
    Derived.Level = 3;
    const SerdeADT DerivedAdt = toAdt(Derived);
    REQUIRE(DerivedAdt.isObject());
    CHECK(DerivedAdt.find("baseName") != nullptr);
    CHECK(DerivedAdt.find("level") != nullptr);
    const auto DerivedBack = fromAdt<testmath::Derived>(DerivedAdt);
    REQUIRE(DerivedBack.has_value());
    CHECK(DerivedBack.value() == Derived);

    // 类型不符: 可恢复错误
    const auto Bad = fromAdt<testmath::Vec2>(SerdeADT{42});
    CHECK(!Bad.has_value());
}

TEST_CASE(ValidationDiagnostics) {
    // 手写注册带"重名字段"的类型 → resolve 出校验诊断
    TypeMeta Meta;
    Meta.Id = makeTypeId("testmath::BadType", "test.bad",
                         impl::fnv1aView("testmath::BadType"), 0);
    Meta.Name = "BadType";
    Meta.Kind = ETypeKind::UserClass;
    Meta.Size = 16;
    Meta.Alignment = 8;
    FieldMeta DupA;
    DupA.Name = "dup";
    FieldMeta DupB;
    DupB.Name = "dup";
    Meta.Fields.push_back(std::move(DupA));
    Meta.Fields.push_back(std::move(DupB));
    TypeMeta *Shell = TypeRegistry::instance().declare(Meta.Id);
    TypeRegistry::instance().define(Shell, std::move(Meta));
    const ResolveReport Report = TypeRegistry::instance().resolve();

    const TypeMeta *Bad = TypeRegistry::instance().findByName("testmath::BadType");
    REQUIRE(Bad != nullptr);
    CHECK(Bad->IsValidated);
    bool HasDuplicate = false;
    for (const std::string &Error : Bad->ValidationErrors) {
        if (Error.find("duplicate field") != std::string::npos) {
            HasDuplicate = true;
        }
    }
    CHECK(HasDuplicate);
    CHECK(!Report.Published.empty());
}

TEST_CASE(UnloadModule) {
    const size_t Before = TypeRegistry::instance().typeCount();
    TypeMeta Meta;
    Meta.Id = makeTypeId("testmath::Temporary", "test.temp",
                         impl::fnv1aView("testmath::Temporary"), 0);
    Meta.Name = "Temporary";
    Meta.Kind = ETypeKind::UserClass;
    TypeMeta *Shell = TypeRegistry::instance().declare(Meta.Id);
    TypeRegistry::instance().define(Shell, std::move(Meta));
    TypeRegistry::instance().resolve();
    CHECK_EQ(TypeRegistry::instance().typeCount(), Before + 1);
    const UnloadReport Report = TypeRegistry::instance().unloadModule("test.temp");
    CHECK_EQ(Report.Removed.size(), size_t(1));
    CHECK(TypeRegistry::instance().findByName("testmath::Temporary") == nullptr);
}

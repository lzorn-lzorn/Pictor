#pragma once
// Reflect.hpp — 运行时反射统一入口(infra::reflect 重写版)。
//
// 分层:
//   TypeId / TypeShape / TraitFlags — 编译期事实的运行时表示(身份/形态/特征)
//   TypeMeta(+TypeOps/AttributeSet) — 稳定 IR(成员/构造/继承/枚举/依赖)
//   Value(ValueRef/ValueBox)        — 类型擦除值载体(借用锚/共享/独占/SBO)
//   Registry                         — declare/define/resolve 三阶段注册管线
//   Entry / Invoker                  — 条目描述符与类型擦除调用胶水
//   Producer                         — 注册宏与注册器(infra 内部接线 serde 桥)
//
// 核心 IR 不感知任何消费者; Producer 是唯一知道 serde 的头(与旧版
// Reflect.hpp 包含 SerdeReflect.hpp 的接线方式一致)。

#include <infra/reflect/impl/TypeName.hpp>
#include <infra/reflect/TraitFlags.hpp>
#include <infra/reflect/TypeId.hpp>
#include <infra/reflect/TypeShape.hpp>
#include <infra/reflect/TypeOps.hpp>
#include <infra/reflect/AttributeSet.hpp>
#include <infra/reflect/TypeMeta.hpp>
#include <infra/reflect/Value.hpp>
#include <infra/reflect/Registry.hpp>
#include <infra/reflect/Entry.hpp>
#include <infra/reflect/Invoker.hpp>
#include <infra/reflect/Producer.hpp>

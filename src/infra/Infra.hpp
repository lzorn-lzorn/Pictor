#pragma once

// ============================ common: 公共基础 =============================

#include <infra/common/Common.hpp>        // 对齐/常量/大小单位/宏 + 标准头集合
#include <infra/common/Exception.hpp>     // 异常兼容宏与错误工具
#include <infra/common/AtomicShared.hpp>
#include <infra/common/SIMDControlByte.hpp>
#include <infra/common/Url.hpp>           // 全引擎通用资源定位器

// ============================ math: 数学 ===================================

#include <infra/math/MathCommon.hpp>
#include <infra/math/MathFast.hpp>
#include <infra/math/Float16.hpp>
#include <infra/math/Simd.hpp>
#include <infra/math/Vector.hpp>
#include <infra/math/Matrix.hpp>
#include <infra/math/Quaternion.hpp>
#include <infra/math/Transform.hpp>
#include <infra/math/Color.hpp>
#include <infra/math/ColorSpace.hpp>
#include <infra/math/Geometry.hpp>
#include <infra/math/DualQuaternion.hpp>
#include <infra/math/Hash.hpp>

// ============================ containers: 容器 =============================

#include <infra/containers/Any.hpp>
#include <infra/containers/Buffer.hpp>
#include <infra/containers/FlatHashTable.hpp>
#include <infra/containers/LinkedHashTable.hpp>
#include <infra/containers/IntrusiveRBTree.hpp>
#include <infra/containers/MPMCQueue.hpp>
#include <infra/containers/ObjectPool.hpp>

// ============================ functions: 工具 ==============================

#include <infra/functions/Optional.hpp>
#include <infra/functions/Flag.hpp>
#include <infra/functions/Tag.hpp>
#include <infra/functions/GId.hpp>
#include <infra/functions/Delegate.hpp>
#include <infra/functions/Handle.hpp>
#include <infra/functions/HandlePool.hpp>
#include <infra/functions/FileWriter.hpp>

// ============================ asset: 资产 ===================================
// 资产容器/导入管线(定位器 Url 见上方 common 段).

// ============================ memory: 内存 =================================

#include <infra/memory/MemoryAllocator.hpp>
#include <infra/memory/EncodedPtr.hpp>
#include <infra/memory/ScratchAllocator.hpp>

// ============================ task: 任务系统 ===============================

#include <infra/task/TaskSystemCommon.hpp>
#include <infra/task/TaskError.hpp>
#include <infra/task/Task.hpp>
#include <infra/task/Job.hpp>
#include <infra/task/Future.hpp>
#include <infra/task/Fiber.hpp>
#include <infra/task/TaskScope.hpp>
#include <infra/task/TaskGraph.hpp>
#include <infra/task/FlowGraph.hpp>
#include <infra/task/TaskSystem.hpp>
#include <infra/task/WorkerPool.hpp>
#include <infra/task/TraceRing.hpp>

// ============================ serde: 序列化 ================================

#include <infra/serde/Serde.hpp>
#include <infra/serde/SerdeADT.hpp>
#include <infra/serde/SerdeEngine.hpp>
#include <infra/serde/SerdeEngineFactory.hpp>
#include <infra/serde/SerdeIniEngine.hpp>
#include <infra/serde/SerdeJsonEngine.hpp>
#include <infra/serde/SerdeTomlEngine.hpp>
#include <infra/serde/SerdeReflect.hpp>
#include <infra/serde/SerdeServer.hpp>
#include <infra/serde/parser/Ini.hpp>
#include <infra/serde/parser/IniFile.hpp>

// ============================ tracer: 基准/追踪 ============================

#include <infra/tracer/Benchmark.hpp>

// ============================ event: 事件系统 ==============================

#include <infra/event/Event.hpp>
#include <infra/event/EventBus.hpp>
#include <infra/event/EventSystem.hpp>

// ============================ string: 字符串 ===============================

#include <infra/string/BasicString.hpp>
#include <infra/string/String.hpp>
#include <infra/string/StringView.hpp>
#include <infra/string/InternTable.hpp>
#include <infra/string/InternedString.hpp>
#include <infra/string/CaseMap.hpp>
#include <infra/string/Classify.hpp>
#include <infra/string/FixedString.hpp>
#include <infra/string/Normalize.hpp>
#include <infra/string/Parse.hpp>
#include <infra/string/StringAlgo.hpp>
#include <infra/string/Transcode.hpp>
#include <infra/string/Unicode.hpp>

// ============================ logger: 日志 =================================

#include <infra/logger/Logger.hpp>

// ============================ platform: 平台抽象 ===========================
// 统一公共头: 平台词汇/六子模块接口/门面/时间原语/编译期平台身份.
#include <infra/platform/GenericPlatform.hpp>


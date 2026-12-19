#pragma once
// ============================================================================
// ResourceLimits.hpp — 导入资源上限(infra/asset 模块)
// ============================================================================
//
// [职责]
//   不可信输入的预算约束: 每个翻译器/步骤在入口自检输入规模, 解析过程中
//   累计检查计数, 超限返回 ImportError{LimitExceeded, ...} —— 不做截断
//   继续(半截产物比显式失败更危险)。缺省值偏向"编辑器宽松、运行时可收紧";
//   引擎/宿主按平台注入更紧的预算(见 ImportServiceConfig::Limits)。

#include <cstddef>
#include <cstdint>

namespace infra::asset {

struct ResourceLimits {
    size_t MaxSourceBytes{512ull << 20};         // 单源文件大小上限
    size_t MaxMeshVertices{16ull << 20};        // 单个网格顶点数上限
    size_t MaxMeshIndices{64ull << 20};         // 单个网格索引数上限
    size_t MaxSceneObjects{65536};              // 单个场景对象数上限
    size_t MaxTexturePixels{16384ull * 16384};  // 图像像素总数上限(防解压炸弹)
    size_t MaxTextureBytes{1ull << 30};         // 解码后像素字节上限
    size_t MaxTextBytes{256ull << 20};          // 文本类负载(JSON/脚本)上限
    uint32_t MaxFaceVertices{64};               // 单面顶点数上限(扇三角化保护)
    size_t MaxDependencies{4096};               // 依赖表条目上限
    size_t MaxCacheEntryBytes{2ull << 30};      // 单条缓存产物上限
};

} // namespace infra::asset

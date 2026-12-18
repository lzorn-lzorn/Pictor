#pragma once
// ============================================================================
// Game.hpp — 游戏模块入口
// ============================================================================
//
// Game 由引擎初始化末段拉起(Initializer 的 GameplaySubsystem, Stage::Gameplay,
// 硬依赖 renderer —— 保证 RHI 系统与 RhiThread 已就绪):
//   * initialize():     创建本游戏的渲染资源(着色器 / 顶点缓冲 / 管线);
//   * tick(dt):   每帧执行 —— 游戏逻辑更新 + 帧录制(三角形), 经 RhiSystem
//                 提交到 RhiThread(提交 + 呈现);
//   * shutdown(): 逆序释放渲染资源, 必须先于 RhiSystem::shutdown(逆拓扑保证).

#include <memory>

namespace pictor::rhi {
class RShader;
class RBuffer;
class RPipeline;
}

namespace pictor {

class Game {
public:
    Game() = default;
    ~Game() = default;

    Game(Game const&) = delete;
    Game& operator=(Game const&) = delete;

    /**
     * @brief 创建游戏渲染资源(着色器 / 顶点缓冲 / 管线)
     * @return 成功为 true; 失败时已创建的部分资源会被释放
     */
    bool initialize();

    /**
     * @brief 主循环单帧: 逻辑更新 + 三角形录制提交
     * @param DeltaSeconds 距上一帧的秒数
     */
    void tick(float DeltaSeconds);

    /**
     * @brief 释放渲染资源(GPU 静止后); 幂等
     */
    void shutdown() noexcept;

private:
    std::shared_ptr<rhi::RShader> VertexShader;
    std::shared_ptr<rhi::RShader> PixelShader;
    std::shared_ptr<rhi::RBuffer> VertexBuffer;
    std::shared_ptr<rhi::RPipeline> Pipeline;
};

} // namespace pictor

// ============================================================================
// Pipeline.cpp — 步骤栈实现 + 缺省管线组合
// ============================================================================

#include <infra/asset/pipeline/Pipeline.hpp>

#include <infra/asset/pipeline/ValidateMeshStep.hpp>
#include <infra/math/Hash.hpp>

#include <memory>
#include <utility>
#include <vector>

namespace infra::asset {

void Pipeline::addStep(std::unique_ptr<IPipelineStep> Step)
{
    if (Step) {
        Steps.push_back(std::move(Step));
    }
}

uint64_t Pipeline::contentHash() const
{
    // 规范字节流: 'P' 'I' 'P' '1' 标签 → 每步 (u8 长度 | stepId 字节 | u32 LE
    // version)。步骤顺序参与哈希(顺序即语义)。
    std::vector<uint8_t> Canonical;
    Canonical.reserve(8 + Steps.size() * 12);
    Canonical.push_back('P');
    Canonical.push_back('I');
    Canonical.push_back('P');
    Canonical.push_back('1');
    for (auto const& Step : Steps) {
        std::string_view const Id = Step->stepId();
        Canonical.push_back(static_cast<uint8_t>(Id.size() & 0xFFu));
        Canonical.insert(Canonical.end(),
                         reinterpret_cast<uint8_t const*>(Id.data()),
                         reinterpret_cast<uint8_t const*>(Id.data() + Id.size()));
        uint32_t const Version = Step->version();
        for (int Shift = 0; Shift < 32; Shift += 8) {
            Canonical.push_back(static_cast<uint8_t>((Version >> Shift) & 0xFFu));
        }
    }
    return infra::hash::fnv1a64(Canonical.data(), Canonical.size());
}

std::expected<void, ImportError>
Pipeline::run(Asset& AssetValue, PipelineContext const& Context) const
{
    for (auto const& Step : Steps) {
        auto Result = Step->run(AssetValue, Context);
        if (!Result) {
            return std::unexpected(std::move(Result.error()));
        }
    }
    return {};
}

PipelineConfig PipelineConfig::defaults()
{
    PipelineConfig Config;

    Pipeline MeshPipeline;
    MeshPipeline.setPipelineId("mesh.v1");
    MeshPipeline.addStep(std::make_unique<ValidateMeshStep>());
    Config.PerType.emplace_back(EAssetType::Mesh, std::move(MeshPipeline));

    Pipeline ScenePipeline;
    ScenePipeline.setPipelineId("scene.v1");
    ScenePipeline.addStep(std::make_unique<ValidateMeshStep>());
    Config.PerType.emplace_back(EAssetType::Scene, std::move(ScenePipeline));

    return Config;
}

Pipeline const* PipelineConfig::findFor(EAssetType Type) const noexcept
{
    for (auto const& [CandidateType, PipelineValue] : PerType) {
        if (CandidateType == Type) {
            return &PipelineValue;
        }
    }
    return nullptr;
}

} // namespace infra::asset

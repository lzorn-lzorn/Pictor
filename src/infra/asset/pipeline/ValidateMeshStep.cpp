// ============================================================================
// ValidateMeshStep.cpp — 网格/场景校验步骤实现
// ============================================================================

#include <infra/asset/pipeline/ValidateMeshStep.hpp>

#include <infra/asset/mesh/MeshData.hpp>
#include <infra/asset/scene/SceneData.hpp>

#include <cmath>
#include <string>

namespace infra::asset {

namespace {

/** @brief 校验单个网格; 返回错误消息(空 = 通过)。 */
[[nodiscard]] std::string validateMesh(MeshData const& Mesh, ResourceLimits const& Limits)
{
    if (Mesh.Vertices.empty() || Mesh.Indices.empty()) {
        return "网格为空(无顶点或索引)";
    }
    if (Mesh.Vertices.size() > Limits.MaxMeshVertices) {
        return "顶点数超过上限";
    }
    if (Mesh.Indices.size() > Limits.MaxMeshIndices) {
        return "索引数超过上限";
    }
    if (Mesh.Indices.size() % 3 != 0) {
        return "索引数不是 3 的倍数(非三角形列表)";
    }
    for (uint32_t const Index : Mesh.Indices) {
        if (Index >= Mesh.Vertices.size()) {
            return "索引越界: " + std::to_string(Index);
        }
    }
    for (MeshVertex const& Vertex : Mesh.Vertices) {
        if (!std::isfinite(Vertex.PositionX) || !std::isfinite(Vertex.PositionY)
            || !std::isfinite(Vertex.PositionZ) || !std::isfinite(Vertex.NormalX)
            || !std::isfinite(Vertex.NormalY) || !std::isfinite(Vertex.NormalZ)
            || !std::isfinite(Vertex.U) || !std::isfinite(Vertex.V)) {
            return "顶点包含非有限值(inf/NaN)";
        }
    }
    return {};
}

} // namespace

std::expected<void, ImportError>
ValidateMeshStep::run(Asset& AssetValue, PipelineContext const& Context)
{
    if (AssetValue.type() != EAssetType::Mesh && AssetValue.type() != EAssetType::Scene) {
        return std::unexpected(makeImportError(
            EImportErrorCode::StepFailed, EImportStage::Pipeline,
            std::string("mesh.validate: 类别 ") + std::string(assetTypeName(AssetValue.type()))
                + " 不适用(仅 Mesh/Scene)"));
    }

    if (AssetValue.type() == EAssetType::Mesh) {
        MeshData const* Mesh = AssetValue.as<MeshData>();
        if (!Mesh) {
            return std::unexpected(makeImportError(
                EImportErrorCode::StepFailed, EImportStage::Pipeline,
                "mesh.validate: 解码失败: " + AssetValue.error()));
        }
        std::string const Error = validateMesh(*Mesh, Context.Limits);
        if (!Error.empty()) {
            return std::unexpected(makeImportError(
                EImportErrorCode::StepFailed, EImportStage::Pipeline,
                "mesh.validate: " + Error));
        }
        Context.Diagnostics.push_back(
            "mesh.validate: 顶点 " + std::to_string(Mesh->Vertices.size())
            + ", 索引 " + std::to_string(Mesh->Indices.size()));
        return {};
    }

    SceneData const* Scene = AssetValue.as<SceneData>();
    if (!Scene) {
        return std::unexpected(makeImportError(
            EImportErrorCode::StepFailed, EImportStage::Pipeline,
            "mesh.validate: 场景解码失败: " + AssetValue.error()));
    }
    if (Scene->Objects.empty()) {
        return std::unexpected(makeImportError(
            EImportErrorCode::StepFailed, EImportStage::Pipeline,
            "mesh.validate: 场景无对象"));
    }
    for (SceneObject const& Object : Scene->Objects) {
        std::string const Error = validateMesh(Object.Mesh, Context.Limits);
        if (!Error.empty()) {
            return std::unexpected(makeImportError(
                EImportErrorCode::StepFailed, EImportStage::Pipeline,
                "mesh.validate: 对象 '" + Object.Name + "': " + Error));
        }
    }
    Context.Diagnostics.push_back(
        "mesh.validate: 场景对象 " + std::to_string(Scene->Objects.size()));
    return {};
}

} // namespace infra::asset

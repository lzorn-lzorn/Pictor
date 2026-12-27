//
// SerdeServer.hpp — 对外提供服务的单例 + 目录(SerdeSpace)/文件(SerdeUnit)抽象
//
// 架构：外部对象 -> SerdeADT（经反射 toAdt）-> SerdeServer -> SerdeSpace(目录)
//       -> SerdeUnit(文件) -> SerdeEngine(具体后端) -> 文件系统。
// SerdeServer 维护根目录；SerdeSpace/SerdeUnit 本质是路径抽象，内部通过文件系统操作。
//

#ifndef INFRA_SERDE_SERVER_HPP
#define INFRA_SERDE_SERVER_HPP

#include <cstddef>
#include <expected>
#include <filesystem>
#include <fstream>
#include <ranges>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <infra/functions/Tag.hpp>
#include <infra/serde/SerdeADT.hpp>
#include <infra/serde/SerdeEngineFactory.hpp>
#include <infra/common/Exception.hpp>

namespace infra{

// ========================= 序列化的目标文件（文件的抽象） =========================
class SerdeUnit {
public:
    SerdeUnit() = default;

    SerdeUnit(std::filesystem::path InPath, ESerdeBackend InBackend)
        : Path(std::move(InPath)),
          Backend(InBackend) {
    }

    // 让本 Unit 对应的文件在磁盘上真实存在（必要时连同父目录一起创建）；
    // 已存在的文件保持原样，不截断、不覆盖
    // @notice 文件系统操作全部走 error_code 重载: 关闭异常(-fno-exceptions)时
    //         错误依然经 std::expected 返回, 保持可恢复。
    std::expected<void, std::string> create() {
        if (Path.empty())
            return std::unexpected("SerdeUnit::create: empty path");

        std::error_code Ec;
        if (const std::filesystem::path Parent = Path.parent_path(); !Parent.empty()) {
            std::filesystem::create_directories(Parent, Ec);
            if (Ec)
                return std::unexpected("SerdeUnit::create: cannot create directory " +
                                       Parent.string() + ": " + Ec.message());
        }

        const bool Exists = std::filesystem::exists(Path, Ec);
        if (Ec)
            return std::unexpected("SerdeUnit::create: cannot stat " + Path.string() + ": " + Ec.message());
        if (!Exists) {
            // 二进制模式：避免 Windows 文本模式把 \n 悄悄改写成 CRLF
            std::ofstream Ofs(Path, std::ios::binary | std::ios::out | std::ios::app);
            if (!Ofs)
                return std::unexpected("SerdeUnit::create: cannot create " + Path.string());
        }
        return {};
    }

    // 将 SerdeADT 经对应后端引擎写入文件
    // @notice 原子写: 引擎先序列化到内存, 再写入与目标同目录的临时文件并校验
    //         流状态, 最后 rename 替换目标 —— 序列化失败 / 写失败 / 落盘失败
    //         均不破坏旧文件。Append 同样经临时文件(旧内容先复制进临时文件
    //         再追加), 替换一步完成。
    // @notice Append 读回语义按后端区分: INI 的多文档拼接按"节合并"可读回;
    //         JSON / TOML / Binary 是单值读取接口, 不承诺读回多值拼接
    //         (多份完整值首尾相连对单值解析器不合法)。
    std::expected<void, std::string> save(const SerdeADT &InAdt, ESerdeMode InMode) {
        SerdeEngine *Engine = getEngineFor(Backend);
        if (!Engine)
            return std::unexpected("SerdeUnit::save: no Engine for backend");
        if (Path.empty())
            return std::unexpected("SerdeUnit::save: empty path");

        std::error_code Ec;
        if (const std::filesystem::path Parent = Path.parent_path(); !Parent.empty()) {
            std::filesystem::create_directories(Parent, Ec);
            if (Ec)
                return std::unexpected("SerdeUnit::save: cannot create directory " +
                                       Parent.string() + ": " + Ec.message());
        }

        // ① 引擎侧先序列化为字节: 失败时目标文件保持原样(旧内容不丢)。
        //    二进制后端走字节接口; 文本后端经文本往返后取字节。
        std::vector<std::byte> Blob;
        if (Backend == ESerdeBackend::Binary) {
            std::expected<std::vector<std::byte>, std::string> Bytes =
                Engine->serializeBytes(InAdt);
            if (!Bytes)
                return std::unexpected(std::move(Bytes.error()));
            Blob = std::move(*Bytes);
        } else {
            PICTOR_TRY {
                std::string const Text = Engine->serialize(InAdt);
                Blob.assign(reinterpret_cast<std::byte const *>(Text.data()),
                            reinterpret_cast<std::byte const *>(Text.data()) + Text.size());
            }
            PICTOR_CATCH (E) {
                return std::unexpected(E.what());
            }
        }

        // ② Append: 把旧内容读进内存并前置(文件不存在视为空; 读失败报错, 不动目标)
        if (InMode == ESerdeMode::Append) {
            std::ifstream Old(Path, std::ios::binary);
            if (Old) {
                std::ostringstream Oss;
                Oss << Old.rdbuf();
                if (Old.bad())
                    return std::unexpected("SerdeUnit::save: cannot read existing " + Path.string());
                std::string const Content = Oss.str();
                std::vector<std::byte> Merged;
                Merged.reserve(Content.size() + Blob.size());
                Merged.insert(Merged.end(),
                              reinterpret_cast<std::byte const *>(Content.data()),
                              reinterpret_cast<std::byte const *>(Content.data()) + Content.size());
                Merged.insert(Merged.end(), Blob.begin(), Blob.end());
                Blob = std::move(Merged);
            }
        }

        // ③ 写入与目标同目录的临时文件(保证 rename 不跨卷), 全程校验流状态
        std::filesystem::path Tmp = Path;
        Tmp += ".tmp";
        std::ofstream Ofs(Tmp, std::ios::binary | std::ios::out | std::ios::trunc);
        if (!Ofs) {
            std::filesystem::remove(Tmp, Ec);
            return std::unexpected("SerdeUnit::save: cannot open temporary file " + Tmp.string());
        }
        if (!Blob.empty()) {
            Ofs.write(reinterpret_cast<char const *>(Blob.data()),
                      static_cast<std::streamsize>(Blob.size()));
        }
        Ofs.flush();
        if (!Ofs) {
            Ofs.close();
            std::filesystem::remove(Tmp, Ec);
            return std::unexpected("SerdeUnit::save: write failed for " + Tmp.string());
        }
        Ofs.close();
        if (Ofs.fail()) {
            std::filesystem::remove(Tmp, Ec);
            return std::unexpected("SerdeUnit::save: close failed for " + Tmp.string());
        }

        // ④ 原子替换: 目标存在时 Windows 下 MSVC 的 rename 直接替换
        //    (MoveFileExW + MOVEFILE_REPLACE_EXISTING); 若实现拒绝, 回退为
        //    "先删目标再重命名"(极短窗口非原子, 但成功路径不丢旧数据)。
        std::filesystem::rename(Tmp, Path, Ec);
        if (Ec) {
            std::error_code EcRm;
            std::filesystem::remove(Path, EcRm);
            if (EcRm)
                return std::unexpected("SerdeUnit::save: cannot replace " + Path.string() +
                                       ": " + Ec.message());
            std::filesystem::rename(Tmp, Path, Ec);
            if (Ec)
                return std::unexpected("SerdeUnit::save: cannot rename temporary file to " +
                                       Path.string() + ": " + Ec.message());
        }
        return {};
    }

    // 从文件读取并经对应后端引擎解析为 SerdeADT(二进制后端走字节接口)
    std::expected<SerdeADT, std::string> load() {
        SerdeEngine *Engine = getEngineFor(Backend);
        if (!Engine)
            return std::unexpected("SerdeUnit::load: no Engine for backend");

        std::ifstream Ifs(Path, std::ios::binary); // 二进制模式读, 原样交给引擎预处理
        if (!Ifs)
            return std::unexpected("SerdeUnit::load: cannot open " + Path.string());
        std::ostringstream Oss;
        Oss << Ifs.rdbuf();
        std::string const Content = Oss.str();

        if (Backend == ESerdeBackend::Binary) {
            return Engine->parseBytes(std::span<std::byte const>{
                reinterpret_cast<std::byte const *>(Content.data()), Content.size()});
        }
        PICTOR_TRY {
            return Engine->parse(Content);
        }
        PICTOR_CATCH (E) {
            return std::unexpected(E.what());
        }
    }

    [[nodiscard]] bool isExist() const noexcept {
        std::error_code Ec;
        return std::filesystem::exists(Path, Ec);
    }

    [[nodiscard]] const std::filesystem::path &path() const noexcept {
        return Path;
    }

    [[nodiscard]] ESerdeBackend backend() const noexcept {
        return Backend;
    }

public:
    Tag Key; // 逻辑 Key 的 8 字节身份(id = 名字哈希), eg "Saved.Player.2026-12-8.ThisUnit"
private:
    std::filesystem::path Path;
    ESerdeBackend Backend{ESerdeBackend::None};
};

// ========================= 目录的抽象 =========================
class SerdeSpace {
public:
    SerdeSpace() = default;

    // 构造即对应磁盘上的真实目录：立即创建（已存在则复用）；
    // bCreateDir = false 时只做路径抽象，不碰磁盘（纯读取路径用，避免凭空留下空目录）
    explicit SerdeSpace(std::filesystem::path InDirPath, bool bCreateDir = true) : Dir(std::move(InDirPath)) {
        if (bCreateDir && !Dir.empty()) {
            std::error_code Ec;
            std::filesystem::create_directories(Dir, Ec); // 不抛异常，失败可用 isExist() 检查
        }
    }

    // 生成该目录下的一个 Unit 文件（dir/name.ext）
    SerdeUnit unit(std::string_view Name, ESerdeBackend InBackend) const {
        std::filesystem::path Path = Dir / (std::string(Name) + "." + std::string(backendExtension(InBackend)));
        return SerdeUnit(std::move(Path), InBackend);
    }

    // 生成并在磁盘上立即落地一个 Unit 文件（目录与空文件都真实存在）
    SerdeUnit createUnit(std::string_view Name, ESerdeBackend InBackend) const {
        SerdeUnit U = unit(Name, InBackend);
        (void) U.create();
        return U;
    }

    [[nodiscard]] bool isExist() const noexcept {
        std::error_code Ec;
        return std::filesystem::exists(Dir, Ec);
    }

    [[nodiscard]] const std::filesystem::path &dir() const noexcept {
        return Dir;
    }

public:
    Tag Key; // 逻辑 Key 的 8 字节身份(id = 名字哈希), eg "Saved.Player.2026-12-8"
private:
    std::filesystem::path Dir;
};

// ========================= 对外单例 =========================
class SerdeServer {
    constexpr static std::string_view WorkSpace = "Serde"; // 序列化根目录名

public:
    static SerdeServer &self() {
        static SerdeServer Instance;
        return Instance;
    }

    void setRoot(std::filesystem::path InRoot) {
        Root = std::move(InRoot);
    }

    [[nodiscard]] const std::filesystem::path &root() const noexcept {
        return Root;
    }

    // 根目录下的某个子目录（构造 SerdeSpace 即创建真实目录）
    SerdeSpace space(std::string_view Name) const {
        return SerdeSpace(Root / Name);
    }

    // 便捷：按 Key（点分路径）序列化 / 反序列化
    // @notice Key 以字符串路径传入（磁盘布局需要名字）；Unit/Space 内部以
    //         Tag(8 字节身份) 承载逻辑 Key, Tag 的序列化集成待后续接入。
    std::expected<void, std::string>
    serialize(const SerdeADT &InAdt, std::string_view Key, ESerdeBackend InBackend, ESerdeMode InMode) {
        return unitFor(Key, InBackend).save(InAdt, InMode);
    }

    std::expected<SerdeADT, std::string>
    deserialize(std::string_view Key, ESerdeBackend InBackend) {
        return unitFor(Key, InBackend, /*bCreateDir=*/false).load();
    }

private:
    SerdeServer() : Root(WorkSpace) {
    }

    // Key 路径 -> Unit：父目录各段交给 SerdeSpace（真实目录），末段交给 SerdeUnit（真实文件）
    [[nodiscard]] SerdeUnit unitFor(std::string_view Key, ESerdeBackend InBackend, bool bCreateDir = true) const {
        const std::vector<std::string> Parts = split(Key, '.');
        const std::string Name               = Parts.empty() ? std::string{} : Parts.back();

        std::filesystem::path Dir = Root;
        for (const std::string &Part: Parts | std::views::take(Parts.size() - 1))
            Dir /= Part;

        SerdeSpace Space(Dir, bCreateDir);
        Space.Key = Tag(Key);

        SerdeUnit Unit = Space.unit(Name, InBackend);
        Unit.Key       = Tag(Key);
        return Unit;
    }

    static std::vector<std::string> split(std::string_view S, char Delim) {
        std::vector<std::string> Parts;
        for (const auto Part: std::views::split(S, Delim))
            Parts.emplace_back(Part.begin(), Part.end());
        return Parts;
    }

private:
    std::filesystem::path Root;
};

} // namespace infra

#endif // INFRA_SERDE_SERVER_HPP

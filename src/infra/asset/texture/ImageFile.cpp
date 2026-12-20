#include <infra/asset/texture/ImageFile.hpp>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_FAILURE_USERMSG
#include <stb/stb_image.h>

#include <fstream>
#include <iterator>

namespace infra::texture {

std::expected<ImageFile, std::string> loadFromMemory(std::span<uint8_t const> Bytes) {
    int Width = 0, Height = 0, Channels = 0;
    stbi_uc* Data = stbi_load_from_memory(Bytes.data(), static_cast<int>(Bytes.size()),
                                          &Width, &Height, &Channels, 4);
    if (!Data) {
        char const* const Reason = stbi_failure_reason();
        return std::unexpected(Reason ? Reason : "未知解码错误");
    }
    ImageFile Out;
    Out.Width = static_cast<uint32_t>(Width);
    Out.Height = static_cast<uint32_t>(Height);
    size_t const Count = static_cast<size_t>(Width) * Height * 4;
    Out.Pixels.assign(Data, Data + Count);
    stbi_image_free(Data);
    return Out;
}

std::expected<ImageFile, std::string> loadFromFile(std::string_view Path) {
    std::ifstream File(std::string(Path), std::ios::binary);
    if (!File) {
        return std::unexpected("无法打开文件: " + std::string(Path));
    }
    std::vector<uint8_t> Bytes((std::istreambuf_iterator<char>(File)),
                               std::istreambuf_iterator<char>());
    if (Bytes.empty()) {
        return std::unexpected("空文件: " + std::string(Path));
    }
    return loadFromMemory(Bytes);
}

} // namespace infra::texture

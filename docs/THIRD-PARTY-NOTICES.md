# Pictor 第三方组件声明(THIRD-PARTY NOTICES)

Pictor 发行包(二进制)中包含或静态链接以下第三方组件。各组件版权归其作者所有,
许可证全文见对应路径或上游仓库。

| 组件 | 用途 | 许可证 | 位置 |
| --- | --- | --- | --- |
| SDL3 | 平台底座(窗口/输入/呈现面) | zlib | external/SDL |
| FreeType | 字体解析/光栅化 | FTL / GPLv2(双许可, 二进制分发按 FTL) | external/freetype |
| HarfBuzz | 文本整形 | MIT(Old MIT) | external/harfbuzz |
| libpng | PNG 编解码 | libpng | external/libpng |
| zlib | 压缩 | zlib | external/zlib |
| KTX-Software | KTX 纹理容器 | Apache-2.0(部分 BSD-3) | external/KTX-Software |
| assimp | 模型导入(如启用) | BSD-3-Clause | external/assimp |
| OpenUSD(如启用) | 场景交换 | Apache-2.0 | external/OpenUSD |
| libavif(如启用) | AVIF 解码 | BSD-2-Clause | external/libavif |
| lz4 | 高速压缩 | BSD-2-Clause | src/infra/network/vendor/lz4 |
| asio | 网络抽象 | BSL-1.0 | src/infra/network/vendor/asio |
| toml++ | TOML 解析 | MIT | src/infra/serde/impl/vendor/toml.hpp |
| tracy / 其它追踪后端(如启用) | 性能追踪 | 见上游 | external/ |

> 重新打包/分发时, 请保留本文件与各组件许可证文本(见 `licenses/` 安装目录),
> 并在最终产品的"关于/法律信息"页附上本声明。

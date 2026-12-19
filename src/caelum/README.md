# Caelum

Caelum 是项目使用的 UI 框架, 其依赖于 infra 中提供的 `GenericPlatform` 族能力:

* `InfraMath` — 数学类型(Vec2f / Color 等);
* `InfraString` — 字符串与 Unicode 转码(UTF-8 → UTF-32 等);
* `PlatformFont` — 字体低层封装(`infra/platform/font`):
  * `IFontManager` / `IFontProvider` — 系统字体发现(枚举/匹配/回退链);
  * `FontTextBackend` — 字体文件解析 / 整形(HarfBuzz)/ 光栅化(FreeType)/
    排版(换行/光标簇).

## Feature

## 文本子系统

* `FontService`(单例)— 字形图集页(1024² RGBA8, 经 `IUIRenderer` 上传)+
  按 (字体, 字形, 像素字号) 的缓存; 低层排版经 infra `FontTextBackend`;
* `TextLayout` — 排好的字形四边形 / 度量 / 光标簇(命中测试与光标吸附);
* `TextLayoutEngine` — 文本控件持有的惰性重建引擎(描述变化才重新排版);
* `TextWidget` — 文本控件(文字/字体路径/颜色/字号/像素缩放/最大行宽);
* `PaintContext::drawTextLayout` — 文本绘制(灰度字形按调制色, 彩色字形直通).

## UI 描述文件

## UI控件属性注册

## 反射流程

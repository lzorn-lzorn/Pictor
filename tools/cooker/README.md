# PictorCooker — 离线资产烘焙 CLI

无窗口依赖的批量资产烘焙命令行工具：遍历源目录中的全部已知源格式，
经 `infra/asset` 导入管线（翻译 -> 管线 -> 多产物）统一烘焙为 `.asset` 文件。

## 用法

```
pictor-cooker <source-path> [--out <目录>] [--platform <标签>]
```

- `<source-path>`：源文件或目录（目录递归遍历，按扩展名白名单识别源格式）；
- `--out`：产物输出目录（缺省 `cooked`，自动创建）；
- `--platform`：目标平台标签（写入导入设置，参与缓存键，缺省平台无关）。

示例：

```
pictor-cooker assets/models --out cooked
```

每个源文件产出一个或多个 `.asset`（多产物以 `_pN` 后缀区分），
逐文件输出 `[OK]`/`[FAIL]` 与管线诊断；任一致命失败退出码为 1。

## 增量缓存

导入结果落在运行目录的 `cache/assets/`（内容寻址产物）与 `assets.db.json`
（导入数据库）。源文件、导入设置、翻译器/管线版本未变时，再次运行直接
`cache hit`，跳过翻译与管线 —— 适合 CI 增量构建。

## 构建

根 CMake 开关 `PICTOR_BUILD_COOKER`（缺省 ON），产物
`bin/PictorCooker.exe`。链接 Infra + 各资产模块，**不依赖窗口/渲染**，
可 headless 运行。

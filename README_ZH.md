# JChemDraft

**原生跨平台 C++20 与全实例化 Vulkan SDF 二维化学结构、立体构象及反应机理绘图软件**

[![License: GPL v3+](https://img.shields.io/badge/License-GPLv3%2B-blue.svg)](LICENSE)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg)](CMakeLists.txt)
[![Platforms](https://img.shields.io/badge/Platforms-Linux%20%7C%20macOS%20arm64%20%7C%20Windows%20x64-brightgreen.svg)](#从源码编译与运行测试)

[English README](README.md) | [中文用户手册 (PDF)](docs/manual/JChemDraft_CN_Manual_0.7.0.pdf) | [English Manual (PDF)](docs/manual/JChemDraft_EN_Manual_0.7.0.pdf) | [更新日志](CHANGELOG.md) | [第三方许可声明](THIRD_PARTY_LICENSES.md) | [源码获取说明](SOURCE-AVAILABILITY.md)

---

## 项目简介

**JChemDraft** 是一款开源、原生跨平台（**Linux**、**macOS Apple Silicon**、**Windows**）的中英双语二维化学结构、立体构象、反应机理与实验图谱绘图软件。

软件基于现代 **C++20** 与 **Qt 6** 构建，结合**多核并行批处理管线**（`ParallelExecutor`）与**单 Draw Call 实例化 Vulkan 1.2（支持回退 Vulkan 1.1；macOS 经 MoltenVK）有符号距离场（SDF）渲染器**，并提供渲染一致的 Qt `QPainter` 软件画布回退模式（`--software-canvas`）。每个化学图元（键、楔形键、环填充、反应箭头、括号与字形）紧凑封装为 **64 字节的 `SdfInstance`**，配合 4096 × 4096 16-bit 抗锯齿 SDF 字形图集（未压缩 32 MiB）与自适应显存预算，在 GPU 路径上以单次实例化绘制调用完成提交。

---

## 核心特性

- **原生多核 + 实例化 Vulkan SDF 渲染**
  - 单次实例化绘制调用提交化学图元（64 字节/`SdfInstance`），支持核显统一内存零拷贝与独显缓冲流式策略，并在无 Vulkan 环境下自动回退 `QPainter` 软件画布；
  - 支持命令行无窗口批量导出（`jchemdraft in.cdxml --export out.svg|pdf|png|jpg`）。
- **出版级有机化学与反应机理绘图**
  - 完整键型与立体化学工具：单/双/三/芳环、实楔/虚楔/空心/波浪/配位/粗键、透视环粗细双键连续外缘接头、三维交叉键断口、芳环外围边并环成萘（`C10H8`）；
  - 弯箭头（2e⁻ / 1e⁻ 鱼钩）、逆合成、空心块与可逆平衡箭头；环填充与闭合钢笔曲线阴影/渐隐；可旋转箭头与标注；括号、轨道与支持实时编辑 $R_f$ 的交互式 TLC 薄层色谱板；
  - 十字箭头“拖页”工具（`PanCanvas`）支持直接单击或拖动**单个原子或单根化学键**，单击空白处或按 `Esc` 取消选中；双击选中连通片段，空白处拖动或双指触控板平动画布。
- **内置化学信息学与双语体验**
  - 原生 CIP `(R)/(S)/(E)/(Z)` 构型感知、有理数高斯消元反应配平、一级 ¹H NMR 裂分模拟、基于 MIT 协议 OPSIN 2.9.0 词表与 IUPAC 蓝皮书规则的原生命名解析器、14 套期刊排版预设（ACS 1996、Nature、RSC、Wiley、Angewandte Chemie、Science of Synthesis 等）与 25 类共 372 个开源二维模板（含严格三配位拓扑校验的 C20/C26/C60/C70 富勒烯笼）；
  - 内置中英双语界面（`编辑 → 设置…` / `Ctrl+,`）及嵌入式 DejaVu Sans 与 Droid Sans CJK 字体。

---

## 格式支持矩阵与已知边界

| 格式 | 打开 / 导入 | 保存 / 导出 | 剪贴板复制 | 需要 `obabel`？ | 说明与当前边界 |
|---|---|---|---|---|---|
| **CDXML** (`.cdxml`) | 支持（GUI 与 CLI） | 支持（GUI） | 支持（`chemical/x-cdxml`） | 否 | 原生双向 XML 读写，兼容常见 ChemDraw 样式、楔形键、箭头、括号与环阴影。**不支持**二进制 `.cdx`。 |
| **MDL V2000 MOL** (`.mol`) | 支持（GUI 与 CLI） | 支持（GUI） | 支持（文本） | 否（仅非 V2000 时回退） | 原生 C++20 V2000 读写，保留楔形键、`M  CHG`、`M  ISO` 与芳香键类型 `4`。 |
| **MDL SDF** (`.sdf`) | 单条记录（GUI 与 CLI） | 单条记录（GUI） | 支持（文本） | 否（仅非 V2000 时回退） | **已知边界**：仅导入首条分子记录；遇到多记录 SDF 或属性块（`> <...>`）会在 `stderr` 打印明确警告且不保留附加属性。 |
| **SMILES** | 支持（粘贴/菜单） | 支持 | 支持 | **是** | 通过独立外部 `obabel` 子进程调用 `-ismi -omol --gen2d` / `-imol -ocan`。 |
| **InChI / InChIKey** | — | — | 支持（复制） | **是** | 仅复制导出，经独立外部 `obabel` 子进程生成。 |
| **ChemDoodle XML 样式/模板** (`.cds`, `.cdt`) | 支持（样式/模板加载器） | 否 | 否 | 否 | 仅支持 XML `.cds`/`.cdt`；**不支持**通用 ChemDoodle JSON。 |
| **W3C SVG 1.1** (`.svg`) | 否 | 支持（GUI 与 CLI `--export`） | 支持 | 否 | 文件导出按 **1:1 物理 `pt` 尺寸**输出（`width`/`height` 与 `viewBox` 及期刊键长预设严格一致），文字默认转为 `<path>` 轮廓保证跨平台不跑版；剪贴板 SVG 采用 2.4× 演示尺寸便于直接粘贴至 PPT/WPS。 |
| **多页矢量 PDF** (`.pdf`) | 否 | 支持（GUI 与 CLI `--export`） | 否 | 否 | 由 Qt `QPdfWriter` 原生按 72 pt/in 输出。 |
| **位图 PNG / JPG** | 否 | 支持（GUI 与 CLI，最高 1200 DPI） | 支持（4K 透明底 PNG） | 否 | CLI `--export` 遇到不支持的扩展名（如 `.eps`）将报错并返回非零退出码。 |

**其他计算边界**：
- **精确质量（Exact Mass）**：对常见元素/同位素采用标准 IUPAC 单同位素质量，未收录的罕见同位素使用近似公式；
- **CIP 构型感知**：配体比较树限制为 7 层以保证复杂环系交互响应；
- **外部 `obabel` 边界**：JChemDraft **零头文件引入、零进程内链接 `libopenbabel`**；未安装 `obabel` 时，原生 `.cdxml`/`.mol` 绘图、编辑与 SVG/PDF/PNG 导出均完整可用，SMILES/InChI 与 2D/3D 构象布局以及词典命中后的 2D 排布需要外部 `obabel`。

---

## 从源码编译与运行测试

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DJCHEMDRAFT_BUILD_TESTS=ON
cmake --build build --parallel
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure -V
```

重建内置开源资源表（可逐字节复现）：

```bash
# 1. 重建 14 套期刊预设 + 25 类 372 个模板
python3 tools/build_open_templates.py --obabel obabel

# 2. 基于 Maven Central 官方 OPSIN 2.9.0 JAR（MIT）重建 IUPAC 词表
#    SHA-256: 2158f88cf55bd81e3fa73fde25e8cb888ed6362f6374653973d8832b9a06becd
python3 tools/compile_iupac_lexicon.py --opsin-jar /path/to/opsin-core-2.9.0.jar
```

---

## 开源协议与作者

- **开源协议**：**GNU General Public License v3.0 or later (`GPL-3.0-or-later`)**，完整正文见 [`LICENSE`](LICENSE)，第三方完整许可正文见 [`LICENSES/`](LICENSES/)，组件与独立 `obabel` 边界说明见 [`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md)，二进制发版对应源码政策见 [`SOURCE-AVAILABILITY.md`](SOURCE-AVAILABILITY.md)。
- **贡献与安全报告**：见 [`CONTRIBUTING.md`](CONTRIBUTING.md) 与 [`SECURITY.md`](SECURITY.md)。
- **作者**：**Jimmy Chen**（个人博客：[https://www.hajimmy.top/](https://www.hajimmy.top/)），引用元数据见 [`CITATION.cff`](CITATION.cff)。

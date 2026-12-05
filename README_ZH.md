# JChemDraft

**原生跨平台 C++20 与全实例化 Vulkan SDF 二维化学结构、立体构象及化学反应机理绘图软件**

[![DOI](https://zenodo.org/badge/DOI/10.5281/zenodo.24877397.svg)](https://doi.org/10.5281/zenodo.24877397)
[![License: GPL v3+](https://img.shields.io/badge/License-GPLv3%2B-blue.svg)](LICENSE)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg)](CMakeLists.txt)
[![Platforms](https://img.shields.io/badge/Platforms-Linux%20%7C%20macOS%20arm64%20%7C%20Windows%20x64-brightgreen.svg)](#从源码编译与运行测试)

[English README](README.md) | [中文用户手册 (PDF)](docs/manual/JChemDraft_CN_Manual_0.7.0.pdf) | [English Manual (PDF)](docs/manual/JChemDraft_EN_Manual_0.7.0.pdf) | [更新日志](CHANGELOG.md) | [第三方许可声明](THIRD_PARTY_LICENSES.md) | [源码获取说明](SOURCE-AVAILABILITY.md)

---

## 项目简介

**JChemDraft** 是一款开源、原生跨平台（**Linux**、**macOS Apple Silicon**、**Windows**），支持中英双语的二维化学结构、立体构象、反应机理与实验图谱预测的绘图软件。

软件基于现代 **C++20** 与 **Qt 6** 构建，结合多核并行批处理管线（`ParallelExecutor`）与单 Draw Call 实例化 Vulkan 1.2（macOS 版本经 MoltenVK）有符号距离场（SDF）渲染器，并提供渲染一致的 Qt `QPainter` 软件画布回退模式（`--software-canvas`）。将每个化学图元（包含键、楔形键、环填充、反应箭头、括号与字形）紧凑封装为 64 字节的 `SdfInstance`，配合抗锯齿 SDF 字形图集与自适应显存预算，在 GPU 路径上以单次实例化绘制调用完成提交。

---

## 核心特性

- **原生多核支持与实例化 Vulkan SDF 渲染**
  - 单次实例化绘制调用提交化学图元（64 字节/`SdfInstance`），支持核显统一内存零拷贝与独显缓冲流式策略，并在无 Vulkan 环境下自动回退 `QPainter` 软件画布；
  - 支持命令行无窗口批量导出（`jchemdraft in.cdxml --export out.svg|pdf|png|jpg`）。
- **支持出版级的有机化学格式要求与反应机理绘图**
  - 完整键型与立体化学工具：单/双/三/芳环、实楔/虚楔/空心/波浪/配位/加粗键；
  - 弯箭头、鱼钩箭头、逆合成、空心块与可逆平衡箭头；环填充与闭合钢笔曲线阴影/渐隐；可旋转箭头与标注；括号、轨道与支持实时编辑 $R_f$ 的交互式 TLC 薄层色谱板；
  - 拖页工具（`PanCanvas`）支持直接单击或拖动单个原子或单根化学键，单击空白处或按 `Esc` 取消选中；双击选中连通片段，空白处拖动或双指触控板平动画布。
- **内置化学信息学与双语支持**
  - 原生 CIP `(R)/(S)/(E)/(Z)` 构型感知、有理数高斯消元反应配平、一级 ¹H NMR 裂分模拟、基于 MIT 协议 OPSIN 2.9.0 词表与 IUPAC 规则的原生命名解析器、14 套期刊排版预设（ACS 1996、Nature、RSC、Wiley、Angewandte Chemie、Science of Synthesis 等）与 25 类共 372 个开源二维模板（例如含严格三配位拓扑校验的 C20/C26/C60/C70 富勒烯笼）；
  - 内置中英双语界面（`编辑 → 设置…` / `Ctrl+,`）及嵌入式 DejaVu Sans 与 Droid Sans CJK 字体。

---

## 格式支持与阈值设定

| 格式 | 打开 / 导入 | 保存 / 导出 | 剪贴板复制 | 是否需要 `obabel`？ | 说明 |
|---|---|---|---|---|---|
| **CDXML** (`.cdxml`) | 支持（GUI 与 CLI） | 支持（GUI） | 支持（`chemical/x-cdxml`） | 否 | 原生双向 XML 读写，兼容常见 ChemDraw 样式、楔形键、箭头、括号与环阴影。**不支持**二进制 `.cdx`。 |
| **MDL V2000 MOL** (`.mol`) | 支持（GUI 与 CLI） | 支持（GUI） | 支持（文本） | 否（仅非 V2000 时回退） | 原生 C++20 V2000 读写，保留楔形键、`M  CHG`、`M  ISO` 与芳香键类型 `4`。 |
| **MDL SDF** (`.sdf`) | 单条记录（GUI 与 CLI） | 单条记录（GUI） | 支持（文本） | 否（仅非 V2000 时回退） | 仅导入首条分子记录；遇到多记录 SDF 或属性块（`> <...>`）会在 `stderr` 打印明确警告且不保留附加属性。 |
| **SMILES** | 支持（粘贴/菜单） | 支持 | 支持 | **是** | 通过独立外部 `obabel` 子进程调用 `-ismi -omol --gen2d` / `-imol -ocan`。 |
| **InChI / InChIKey** | — | — | 支持（复制） | **是** | 仅复制导出，经独立外部 `obabel` 子进程生成。 |
| **ChemDoodle XML 样式/模板** (`.cds`, `.cdt`) | 支持（样式/模板加载器） | 否 | 否 | 否 | 仅支持 XML `.cds`/`.cdt`；**不支持**通用 ChemDoodle JSON。 |
| **W3C SVG 1.1** (`.svg`) | 否 | 支持（GUI 与 CLI `--export`） | 支持 | 否 | 文件导出按 **1:1 物理 `pt` 尺寸**输出（`width`/`height` 与 `viewBox` 及期刊键长预设严格一致），文字默认转为 `<path>` 轮廓；剪贴板 SVG 采用 2.4× 演示尺寸便于直接粘贴至文稿或演示的幻灯片中。 |
| **多页矢量 PDF** (`.pdf`) | 否 | 支持（GUI 与 CLI `--export`） | 否 | 否 | 由 Qt `QPdfWriter` 原生按 72 pt/in 输出。 |
| **位图 PNG / JPG** | 否 | 支持（GUI 与 CLI，最高 1200 DPI） | 支持（4K 的透明底 PNG） | 否 | CLI `--export` 遇到不支持的扩展名（如 `.eps`）将报错并返回非零退出码。 |

**其他细节说明**：
- **精确质量（Exact Mass）**：对常见元素/同位素采用标准 IUPAC 单同位素质量，未收录的罕见同位素使用近似公式；
- **CIP 构型感知**：配体比较树限制为 7 层以保证复杂环系交互响应；
- **外部 `obabel` 的调用**：JChemDraft 的内核代码未引用 GPL-2.0-only 的 `obabel`。JChemDraft 原生支持 `.cdxml`/`.mol` 绘图、编辑与 SVG/PDF/PNG 导出，仅仅只有 SMILES/InChI 与 2D/3D 构象布局以及词典命中后的 2D 排布需要调用外部的 `obabel`。

---

## 从源码编译与运行测试

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DJCHEMDRAFT_BUILD_TESTS=ON
cmake --build build --parallel
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure -V
```

重建内置开源资源表：

```bash
# 1. 重建的 14 套期刊预设与 25 类 372 个模板
python3 tools/build_open_templates.py --obabel obabel

# 2. 基于 Maven Central 官方 OPSIN 2.9.0 JAR（MIT）重建 IUPAC 词表
#    SHA-256: 2158f88cf55bd81e3fa73fde25e8cb888ed6362f6374653973d8832b9a06becd
python3 tools/compile_iupac_lexicon.py --opsin-jar /path/to/opsin-core-2.9.0.jar
```

---

## 开源协议与作者

- **开源协议**：**GNU General Public License v3.0 or later (`GPL-3.0-or-later`)**，完整正文见 [`LICENSE`](LICENSE)，第三方完整许可正文见 [`LICENSES/`](LICENSES/)，组件与独立 `obabel` 边界说明见 [`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md)，二进制发版对应源码政策见 [`SOURCE-AVAILABILITY.md`](SOURCE-AVAILABILITY.md)。
- **贡献与安全报告**：见 [`CONTRIBUTING.md`](CONTRIBUTING.md) 与 [`SECURITY.md`](SECURITY.md)。
- **作者**：**Jimmy Chen**（项目介绍页：[www.hajimmy.top/jchemdraft](https://www.hajimmy.top/jchemdraft)），永久软件归档 DOI：[10.5281/zenodo.24877397](https://doi.org/10.5281/zenodo.24877397)，引用元数据见 [`CITATION.cff`](CITATION.cff)。

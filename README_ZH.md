# JChemDraft

**原生跨平台 C++20 与 Vulkan 1.2 二维化学结构机理绘图、三维量子化学建模、GPU 分子轨道/静电势可视化与波谱分析套件**

[![ChemRxiv Preprint](https://img.shields.io/badge/ChemRxiv-10.26434%2Fchemrxiv.15013510%2Fv2-2b6cb0.svg)](https://doi.org/10.26434/chemrxiv.15013510/v2)
[![Zenodo](https://zenodo.org/badge/DOI/10.5281/zenodo.25185178.svg)](https://doi.org/10.5281/zenodo.25185178)
[![License: GPL v3+](https://img.shields.io/badge/License-GPLv3%2B-blue.svg)](LICENSE)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg)](CMakeLists.txt)
[![Platforms](https://img.shields.io/badge/Platforms-Linux%20%7C%20MacOS%20arm64%20%7C%20Windows%20x64-brightgreen.svg)](#从源码编译与运行测试)

[English README](README.md) | [中文用户手册 (PDF)](docs/manual/JChemDraft_CN_Manual_2.0.0.pdf) | [中文用户手册 (MD)](docs/manual/JChemDraft_CN_Manual_2.0.0.md) | [English Manual (PDF)](docs/manual/JChemDraft_EN_Manual_2.0.0.pdf) | [English Manual (MD)](docs/manual/JChemDraft_EN_Manual_2.0.0.md) | [更新日志](CHANGELOG.md) | [第三方许可声明](THIRD_PARTY_LICENSES.md) | [源码获取说明](SOURCE-AVAILABILITY.md)

<p align="center">
  <img src="docs/manual/figures/main_window.png" alt="JChemDraft MacOS 版本主界面" width="100%">
  <br>
  <sub><b>MacOS 版本主界面</b></sub>
</p>

<p align="center">
  <img src="docs/manual/figures/feature_overview.png" alt="JChemDraft 核心功能总览" width="100%">
  <br>
  <sub><b>界面与功能总览</b></sub>
</p>

<p align="center">
  <img src="docs/manual/figures/structure_menu.png" alt="JChemDraft 丰富的功能界面" width="93%">
  <br>
  <sub><b>丰富的功能界面</b></sub>
</p>

---

## 项目简介

**JChemDraft** 是一款开源、原生跨平台（**Linux**、**MacOS**、**Windows**）、支持中英双语的化学结构与计算化学桌面平台，深度融合了出版级**二维化学结构式与反应机理绘图**以及全栈**三维量子化学建模、Vulkan GPU 分子轨道/静电势（ESP）实时渲染与波谱分析工作台**。

软件基于现代 **C++20** 与 **Qt 6** 构建，结合多核并行计算管线（`ParallelExecutor`）与双引擎 **Vulkan 1.2** 硬件加速架构（MacOS 经 MoltenVK 驱动，并提供多核软件/CPU 自动回退）：
1. **二维单 Draw Call 实例化 Vulkan SDF 矢量画布**：将化学键、立体楔形键、环填充、机理弯箭头、括号、反应投料表、嵌入位图与抗锯齿 SDF 字形封装为紧凑的 64 字节 `SdfInstance`，单次实例化调用即可完成渲染；
2. **三维量子化学建模与波函数可视化工作台**：采用解析光线投射球柱体（Ray-Cast Impostors）与 Vulkan 1.2 计算着色器（`orbital_grid.comp`、`esp_surface.comp`）实现分子轨道（MO）、电子云密度、多层等值云与静电势（ESP）映射曲面的 GPU 加速求解，支持无价态限制量子建模、笛卡尔与内坐标（`Z-Matrix`）实时互编、Gaussian 16（`.gjf`）与 ORCA 6（`.inp`）输入文件生成、Opt/IRC/PES/Freq 轨迹播放器与可调半高全宽（FWHM）的 IR/UV-Vis/ECD 波谱模拟。

---

## v2.0.0 新增特性与重大升级

### 全栈三维量子化学建模、Vulkan GPU 轨道与波谱分析工作台
- **一键 2D→3D 保立体构型联动建模（`Ctrl+Shift+3` / `⌘⇧3` 或左侧工具栏醒目 `3D` 按钮）**：圈选任意二维结构（或直接转换整张画布，跨边界切断键自动补氢封端），通过内置解析梯度 UFF 力场在保持 `(R)/(S)` 楔形手性与 `(E)/(Z)` 双键构型的前提下快速生成三维结构，并独立弹出 3D 量子建模工作台窗口。
- **主视口优先架构、浮窗智能下沉（独立置顶图钉）、全 3D 模块自适应拉伸与 `4×4` 圆角图标统一建模工具箱**：三维建模主画布占据 **100% 中央视野**，顶部采用窄屏自动折行、零 `»` 折叠溢出的原生控制栏（集成直达的**查询 / 建模 / 套索 / 删除**快捷模式按钮，窄至 580 px 亦无裁切）。所有 3D 悬浮工具窗（建模工具箱、渲染与材质工作室、坐标编辑器、轨道/波函数浮窗、曲线/光谱窗）均为无父级独立对等窗口，**点击主界面时自动智能下沉不遮挡画布**，并各自提供默认关闭的**置顶窗口（Pin）**图钉开关；整个 3D 模块主窗与全部工具/弹窗均支持与 2D 主界面一致的自由自适应拉伸：
  - **`4×4` 圆角正方形矢量图标统一建模与内坐标（SmartSlide）工具箱**：将 16 项核心操作（查看/测量、**套索框选 `L`**、**套索减选 `Shift+L`**、**全选/清空 `⌘A`/`Esc`**、元素构建、环与基团、键长/键级、角/二面角、智能加氢、去氢工具、鬼原子 `Bq`、删原子/键、力场优化、点群对称、构建分子簇、三维坐标表）与快速选区栏集成于同一悬浮窗，下方联动切换自适应完整 `Z=1–118` 元素周期表（高亮当前选中元素，紧贴下方提供可一键点击的**可视化配位构型片段条**、**常见价态提示卡片**与金色 **Link-Point** 3D 预览小窗）、环系/取代基库、**SmartSlide** 无价态限制键长/键角/二面角/任意键级（`0.0–3.0`）滑块，以及加氢与 **NICS(0) / NICS(1) / NICS($d$) / BSSE `Bq`** 专项面板。
  - **VMD 风格 Vulkan 1.2 GPU 加速渲染、`CPK` / `Lines` 与实时材质工作室**：在 Vulkan 1.2 球/柱/等值面着色器中原生支持 **`CPK`**、**`Lines`**、**`球棍`**、**`棍状 (Licorice)`**、**`空间填充 (VDW)`** 与 **`骨架管状`** 显示模式，实时调节 **`球半径缩放 (Sphere Scale)`**、**`键粗细 (Bond Radius)`**、多重键、氢原子与氢键开关；内置 5 套配色模式（**`元素 CPK`**、**`VMD 经典配色`（青色碳）**、**`部分电荷谱图`**、**`原子序号渐变`**、**`分子片段着色`**）与 **13 套 GPU 表面材质预设**（`AOChalky`、`AOShiny`、`AOEdgy`、`Opaque`、`Glossy`、`HardPlastic`、`BrushedMetal`、`MetallicPastel`、`Edgy`、`EdgyShiny`、`Goodsell`、`Glass`、`Custom`），支持实时调节环境光/漫反射/高光/光泽度/金属感/描边与不透明度、解析邻居立体角 **GPU 环境光遮蔽（AO）**、统一从后到前深度排序的 **Fresnel 角度调制玻璃透明（VMD Glass）**、**深度雾化（Depth Cueing）**及交互式主光源方位角/仰角调节。
  - **精确深度优先拾取、实时帧交互、主视口右键原子标签（`C` / `(7,C)`）与 `设置 → 颜色` 自定义配色**：点选、删除与套索统一作用于当前显示的轨迹预览或振动动画位移帧，与多重键渲染几何 1:1 对齐，支持缩入 VDW 球体内部的出口面精确拾取与原子/化学键精确深度仲裁。在 3D 主界面任意位置点击右键即可一键开启全分子原子元素符号（如 `C`）或实际文件原子序号标签（如 `(7,C)`），并在 `设置… → 颜色 / Color`（或 3D 顶栏`颜色…`）中自由定制标签文字颜色、高对比描边轮廓、字号以及任意元素（`Z=1–118`、`Bq`、`X`）的三维渲染配色。
  - **视角导航 vs. `Option/Alt` 真实三维坐标编辑与笛卡尔/内坐标（`Z-Matrix`）实时编辑器**：明确区分纯相机视角旋转平移与按住 `Option/Alt` 对选中原子（含套索批量选中子集）或分子片段施加真实三维空间旋转、平移及景深位移，并在独立悬浮窗中提供可编辑的 **Cartesian `XYZ`** 与 **Internal `Z-Matrix`**（原位 NeRF 精确重构）双页表格；撤销/重做同位素、簇编号或冻结标记等纯元数据修改时完整保留已挂载的波函数、ESP 立方体与轨道等值面。
- **Vulkan 1.2 计算着色器分子轨道 / 电子云 / ESP 等值面与插件化波函数加载**：硬件计算着色器直接评估笛卡尔与纯球谐（`5D`/`7F`/`9G`）高斯壳层，实时提取分子轨道（$\alpha/\beta$、HOMO/LUMO）、总电子密度、自旋密度、多层电子云及解析 Boys 函数静电势（ESP）映射曲面；内置扩展休克尔（EHT）秒级轨道预览、外部 `xtb`（`GFN2-xTB`/`GFN-FF`）联动，以及支持 `.fchk`/`.fch`、`.molden`/`.molden.input`、`.cub`/`.cube` 与二进制 `.chk`/`.gbw`（自动桥接本机 `formchk`/`orca_2mkl`）的插件架构，支持先导入结构再按 Kabsch $SO(3)$ 刚体对齐叠加波函数。
- **可自由编辑的 Gaussian 16（`.gjf`）与 ORCA 6（`.inp`）输入生成器及广泛输出兼容**：支持导出和解析**笛卡尔 `XYZ`** 与**符号内坐标 `Z-Matrix`**（`* gzmt`），涵盖同位素、多分片 `Fragment=k` 电荷/自旋指定、冻结原子、`ModRedundant`/`%geom` 内坐标约束与柔性扫描、重元素自动 `GenECP`/`def2-ECP` 以及用户可完全自由改写的关键词与脚本文本框；兼容读取 Gaussian/ORCA `.out`/`.log`、`Z-Matrix orientation:`、符号笛卡尔扫描、`QST2/QST3`、刚性/柔性势能面扫描（PES Scan）、IRC 反应路径与 `.hess` 文件。
- **Opt / IRC / PES / Freq 全功能轨迹播放器、自主偶极矩 `μ` 开关与可调半高全宽（FWHM）波谱**：支持**正放（`1→N`）**、**倒放（`N→1`）**、**往返播放（`1↔N`）**、循环开关、`1–120 FPS` 帧率、`1–50` 帧间隔跳帧、时间轴拖拽与**将当前帧采纳为工作结构**（支持撤销）；顶部工具栏提供由用户自主决定显隐的**`偶极矩 μ`**开关（默认关闭）；支持同位素质量加权 Eckart Hessian 实时重算、沿虚频位移消除过渡态/鞍点虚频，以及可自由设置 **FWHM 半高全宽**的 **IR**、**UV-Vis** 与 **ECD** 光谱展宽与 CSV/PNG 导出。

---

## 历史版本亮点（v1.0.1）

### 新增功能
- **圆弧箭头中点弧度调节手柄**：选中任意预设弯角圆弧箭头（顺/逆时针 `90°`/`120°`/`180°`/`270°`）后，曲线中点将显示交互手柄，可直接拖拽平滑调节整体弯曲弧度与凸向（按住 `Shift` 吸附预设角度）。
- **文本框自动折行重排（选区拉伸与原位编辑拉伸）**：单独选中画布上的已书写文本框时，拖拽四角或四边即可调整框宽/框高并自动重排文字（不缩放字号，旋转态同步锁定对边/对角）；进入原位文本编辑时，拖拽右侧、底部或右下角手柄可实时调节后续排版换行宽度与高度，并支持 CDXML `WordWrapWidth` 与 `LineStarts` 双向兼容。
- **多元素原子标签的按元素智能定位电荷与符号**：在多元素原子标签（如 `HI3`、`COOH`、`NH2`）上放置电荷、自由基或孤对电子时，自动按元素识别各个原子并高亮当前悬停目标，避让文字后精准锚定到对应元素；支持在旋转、翻转、增删键及局部拖拽导致基团反向（如 `COOH` ↔ `HOOC`）时自动跟随原目标元素，并兼容标准 CDXML `<graphic GraphicType="Symbol">` 读写。

### 改进与修复
- **丝滑结束箭头绘制与空白处单击快速释放**：绘制完箭头后立即干净收尾，不再自动框选残留控制点；即便手动选中箭头，在画布空白处单击一次即可快速取消选中与操控状态。
- **CDXML、框选与预览稳定性修复**：避免外部 CDXML 含 `<represent attribute="Charge"/>` 的符号图形与原子电荷重复显示、保留外部符号缩放尺寸、修正空段落 `LineStarts` 索引、统一继承字体与自动下标开关下的裁剪导出与框选/套索命中范围、修复选中方框内角与外框缩放角手柄优先级冲突，并完善软件画布下共振与可逆平衡箭头的拖拽预览。

---

## 历史版本亮点（v1.0.0）

### 新增功能
- **图片拖入插入、GPU 渲染与旋转/拉伸/裁剪/剪切**：支持拖拽或通过`文件 → 插入图片…`导入 PNG/JPG/BMP/GIF/SVG/TIFF 图像，接入 Vulkan GPU 渲染并兼容 CDXML `<embeddedobject>`、SVG 与 PDF 导出；支持顶部手柄自由旋转（按住 `Shift` 15° 吸附）、四角等比缩放、四边独立拉伸（旋转态对边锁定）、画布原位交互裁剪（`Enter` 确认 / `Esc` 取消 / 完整撤销）及 `Ctrl+X` 剪切复制。
- **跨窗口与外部程序无缝剪贴板互操作**：支持不同 JChemDraft 窗口间以及与外部化学绘图工具间无缝复制粘贴可编辑结构（CDXML / CDX / MDL），并支持从 PNG `iTXt` 与 SVG `<metadata>` 内嵌数据恢复编辑（双击含内嵌结构的图片即可原位还原）。
- **顺时针 / 逆时针圆弧箭头与单电子 / 孤对电子推电子箭头**：箭头与原子映射面板扩展为 `3×6`，完整提供顺时针与逆时针 `270°/180°/120°/90°` 圆弧箭头、顺时针/逆时针单电子自由基鱼钩箭头（`•`）与孤对电子双电子推电子箭头（`••`），并支持拖拽按 `Shift` 实时翻转方向。
- **全对象水平与垂直镜像翻转（`Ctrl+Shift+H` / `Ctrl+Shift+V`）**：水平与垂直镜像翻转全面覆盖非结构元素，包括反应箭头（自动反转圆弧凸向与鱼钩朝向）、钢笔曲线、边框、括号、分子轨道（同步映射 `d`/`f` 相位掩码）、符号、标注、TLC 板（水平翻转自动反转泳道顺序）、投料表与旋转图片。
- **减少页面、双向滚动条与可配置联网更新检查**：页面管理新增`- 右侧页` / `- 下方页`缩减控制（带内容保护弹窗与 100 页上限），画布新增横纵双向滚动条，并支持启动自动检测与设置面板手动检查 GitHub Releases 更新（接口地址可自定义）。

### 改进与修复
- **自动补氢支持原位编辑删改**：保留自动补加隐式氢机制的同时，在原子原位文本编辑中支持直接删改显示的氢原子（如过渡态虚线键 `BrH → Br`、`OH/HO → O`、`NH2/H2N → NH`、`15NH2 → 15NH`、带电 `NH3+ → N+`），并通过 CDXML `NumHydrogens` 与 V2000 显式价态无损持久化。
- **界面布局、CDXML 与导出稳定性修复**：修复打开大型多页 `.cdxml` 文件时右侧抽屉被挤压的问题，修复 180° 半圆弧 CDXML 往返方向一致性，修复剪切/粘贴保留原子映射编号，并加固显存预算、字体边界检测与 PDF/SVG/PNG 导出校验。

---

## 核心特性

- **原生多核支持与实例化 Vulkan SDF 渲染**
  - 单次实例化绘制调用提交化学图元（64 字节/`SdfInstance`，单帧初始缓冲仅占 512 KiB，64 位设备自适应提供至少 2 GiB 显存上限以容纳逾 3,350 万个图元），支持核显统一内存零拷贝与独显缓冲流式策略，并在无 Vulkan 环境下自动回退 `QPainter` 软件画布；
  - 支持命令行无窗口批量导出（`jchemdraft in.cdxml --export out.svg|pdf|png|jpg`）。
- **强大的 ChemDraw CDXML 原生双向兼容性**
  - 无需外部依赖，原生双向解析与写出 `.cdxml` 文档（注：不支持私有二进制 `.cdx`），高精度识别并还原：
    - **版面、色彩与富文本精度**：精确还原物理 `pt` 坐标与三维 `xyz` 坐标、多页画布网格（`HeightPages`/`WidthPages`）、全局键长线宽与双键间距参数、`<colortable>` RGB 墨水色与原子及化学键高亮底色，以及 `<fonttable>` 字体族、字号、粗斜体与 `<s>` 上下标富文本样式段；
    - **原子、基团缩写与立体标记精度**：完整识别同位素质量数、形式电荷、跨嵌套 `<fragment>` 继承的可见 `(R)/(S)` 构型与原子编号 `<objecttag>` 标记、`Nickname` 常见基团缩写（如 `Boc`、`OTs`、`CF3`，自动过滤隐藏展开子图避免重影）、多中心配位节点（$\eta^n$ `MultiAttachment`）及可变连接点（`VariableAttachment` / `ExternalConnectionPoint`）；
    - **键型、机理箭头与矢量着色精度**：精准解析单键、双键、居中双键、三键、芳环与半虚线双键，实楔、虚楔、空心楔、平行虚线、波浪键、前侧加粗透视双键及化学键前后置遮罩层级；完整还原直线、任意弧度电子转移弯箭头、单电子鱼钩箭头、逆合成、空心块、可逆平衡、共振与禁阻（打叉或双斜杠）反应箭头，以及三次贝塞尔开放或闭合曲线、`Solid`/`Shaded`/`Faded` 渐变填充、`<ColoredMolecularArea>` 芳环填色、单双侧方括号/圆括号/花括号及带阴影圆角矩形与椭圆边框。
- **支持出版级的有机化学格式要求与反应机理绘图**
  - 完整键型与立体化学工具：单/双/三/芳环、实楔/虚楔/空心/波浪/配位/加粗键；
  - 弯箭头、鱼钩箭头、逆合成、空心块与可逆平衡箭头；环填充与闭合钢笔曲线阴影/渐隐；可旋转箭头与标注；括号、轨道与支持实时编辑 $R_f$ 的交互式 TLC 薄层色谱板；
  - 拖页工具（`PanCanvas`）支持直接单击或拖动单个原子或单根化学键，单击空白处或按 `Esc` 取消选中；双击选中连通片段，空白处拖动或双指触控板平动画布。
- **内置化学信息学与双语支持**
  - 原生 CIP `(R)/(S)/(E)/(Z)` 构型感知、有理数高斯消元反应配平、一级 ¹H NMR 裂分模拟、由开源 GraalVM Community Edition 预编译为免 Java 原生辅助进程（`jchemdraft-opsin`）的 MIT 协议剑桥 OPSIN 2.9.0 系统化学命名解析器（辅以内置 C++20 词表兜底与反向 IUPAC 命名生成）、14 套期刊排版预设（ACS 1996、Nature、RSC、Wiley、Angewandte Chemie、Science of Synthesis 等）与 25 类共 372 个开源二维模板（例如含严格三配位拓扑校验的 C20/C26/C60/C70 富勒烯笼）；
  - 内置中英双语界面（`编辑 → 设置…` / `Ctrl+,`）及嵌入式 DejaVu Sans 与 Droid Sans CJK 字体。
- **更多的内置工具**
  - 二维整洁化、平面上模拟三维构象扭转、透视旋转、景深阴影、立体构型标定、键前后置遮罩、基团缩写收展、多中心配位、可变连接点、元素与同位素、多肽序列构建、反应配平、逆合成断键、交互式反应投料表与 ELN 导出、氢谱模拟、化合价检查、凯库勒切换、结构翻转、透视倾斜、对齐与分布、系统命名、名称转结构、结构模板库、期刊样式预设、薄层色谱板、分子轨道模板、精确质量分析。

---

## 格式支持与阈值设定

| 格式 | 打开 / 导入 | 保存 / 导出 | 剪贴板复制 | 是否需要 `obabel`？ | 说明 |
|---|---|---|---|---|---|
| **CDXML** (`.cdxml`) | 支持（GUI 与 CLI） | 支持（GUI） | 支持（`chemical/x-cdxml`） | 否 | 原生双向 XML 读写，兼容常见 ChemDraw 样式、楔形键、箭头、括号与环阴影。**不支持**二进制 `.cdx`。 |
| **MDL V2000 MOL** (`.mol`) | 支持（GUI 与 CLI） | 支持（GUI） | 支持（文本） | 否（仅非 V2000 时回退） | 原生 C++20 V2000 读写，保留楔形键、`M  CHG`、`M  ISO` 与芳香键类型 `4`。 |
| **MDL SDF** (`.sdf`) | 单条记录（GUI 与 CLI） | 单条记录（GUI） | 支持（文本） | 否（仅非 V2000 时回退） | 仅导入首条分子记录；遇到多记录 SDF 或属性块（`> <...>`）会在 `stderr` 打印明确警告且不保留附加属性。 |
| **SMILES** | 支持（粘贴/菜单） | 支持 | 支持 | **是** | 通过独立外部 `obabel` 子进程调用 `-ismi -omol --gen2d` / `-imol -ocan`。 |
| **InChI / InChIKey** | — | — | 支持 | **是** | 仅复制导出，经独立外部 `obabel` 子进程生成。 |
| **ChemDoodle XML 样式/模板** (`.cds`, `.cdt`) | 支持（样式/模板加载器） | 否 | 否 | 否 | 仅支持 XML `.cds`/`.cdt`；**不支持**通用 ChemDoodle JSON。 |
| **W3C SVG 1.1** (`.svg`) | 否 | 支持（GUI 与 CLI `--export`） | 支持 | 否 | 文件导出按 **1:1 物理 `pt` 尺寸**输出（`width`/`height` 与 `viewBox` 及期刊键长预设严格一致），文字默认转为 `<path>` 轮廓；剪贴板 SVG 采用 2.4× 演示尺寸便于直接粘贴至文稿或演示的幻灯片中。 |
| **多页矢量 PDF** (`.pdf`) | 否 | 支持（GUI 与 CLI `--export`） | 否 | 否 | 由 Qt `QPdfWriter` 原生按 72 pt/in 输出。 |
| **位图 PNG / JPG** | 否 | 支持（GUI 与 CLI，最高 1200 DPI） | 支持（4K 的透明底 PNG） | 否 | CLI `--export` 遇到不支持的扩展名（如 `.eps`）将报错并返回非零退出码。 |
| **Gaussian 输入文件** (`.gjf`, `.com`) | 支持（3D 工作台） | 支持（笛卡尔 `XYZ` 与符号 `Z-Matrix`） | 支持（实时文本） | 否 | 支持 `Bq` / `El-Bq` / `X`、`Iso=`、`Fragment=k`、`-1` 冻结标志、`ModRedundant` 约束/扫描、`GenECP`、`geom=connectivity`、符号变量及 `QST2`/`QST3`。 |
| **ORCA 输入文件** (`.inp`) | 支持（`* xyz` 与 `* gzmt`） | 支持（`* xyz` 与 `* gzmt`） | 支持（实时文本） | 否 | 支持 `DA` / `El:`、`Sym(frag)`、`M = <mass>`、`%pal`、单核 `%maxcore`、`%geom` 0 基约束/扫描及 `def2-ECP`。 |
| **Gaussian / ORCA 输出与轨迹** (`.out`, `.log`, `.xyz`, `.hess`) | 支持（3D 工作台） | `.xyz` 导出 | — | 否 | 解析 Opt 四项收敛曲线、刚性/柔性 PES Scan、IRC 路径、简正振动模式、解析 `.hess`、Mulliken 电荷、偶极矩及 TD-DFT UV-Vis/ECD 激发态。 |
| **波函数与体数据文件** (`.fchk`, `.fch`, `.molden`, `.molden.input`, `.cub`, `.cube`, `.chk`, `.gbw`) | 支持（插件架构） | — | — | 否 | 原生 C++20 直读 `.fchk`、`.molden` 与 `.cube`；二进制 `.chk` 与 `.gbw` 在本机装有 `formchk` 或对应版本 `orca_2mkl` 时自动后台转换加载。 |

**其他细节说明**：
- **精确质量**：对常见元素/同位素采用标准 IUPAC 单同位素质量，未收录的罕见同位素使用近似公式；
- **CIP 构型感知**：配体比较树限制为 7 层以保证复杂环系交互响应；
- **外部 `obabel` 的调用**：JChemDraft 的内核代码未引用 GPL-2.0-only 的 `obabel`。JChemDraft 原生支持 `.cdxml`/`.mol` 绘图、编辑与 SVG/PDF/PNG 导出，仅仅只有 SMILES/InChI 与 2D/3D 构象布局以及词典命中后的 2D 排布需要调用外部的 `obabel`。

---

## 从源码编译与运行测试

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DJCHEMDRAFT_BUILD_TESTS=ON
cmake --build build --parallel
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure -V
```

重建内置开源资源表与免 Java 原生 OPSIN 辅助程序：

```bash
# 1. 重建 14 套期刊预设与 25 类 372 个模板
python3 tools/build_open_templates.py --obabel obabel

# 2. 基于 GraalVM Community Edition 21 将 MIT 协议 OPSIN 2.9.0 编译为免 Java 原生可执行文件
python3 tools/build_opsin_native.py

# 3. 基于 Maven Central 官方 OPSIN 2.9.0 JAR（MIT）重建内置兜底 IUPAC 词表
#    SHA-256: 2158f88cf55bd81e3fa73fde25e8cb888ed6362f6374653973d8832b9a06becd
python3 tools/compile_iupac_lexicon.py --opsin-jar /path/to/opsin-core-2.9.0.jar
```

---

## 参考文献

JChemDraft 的开发参考或集成了以下开源软件、图形学算法与国际纯粹与应用化学联合会（IUPAC）标准规范，特此致谢：

1. **OPSIN（系统化学命名解析）**：Lowe, D. M.; Corbett, P. T.; Murray-Rust, P.; Glen, R. C. Chemical Name to Structure: OPSIN, an Open Source Solution. *J. Chem. Inf. Model.* **2011**, *51* (3), 739–753. https://doi.org/10.1021/ci100384d （`MIT` 协议，https://github.com/dan2097/opsin）
2. **GraalVM Community Edition（免 JVM 原生二进制静态编译）**：Wimmer, C.; Stancu, C.; Hofer, P.; Jovanovic, V.; Wögerer, P.; Kessler, P. B.; Pliss, O.; Würthinger, T. Initialize Once, Start Fast: Application Initialization at Build Time. *Proc. ACM Program. Lang.* **2019**, *3* (OOPSLA), 184. https://doi.org/10.1145/3360610 （OpenJDK GraalVM Community Edition，https://github.com/graalvm/graalvm-ce-builds，`GPL-2.0-only WITH Classpath-exception-2.0`）
3. **Open Babel（进程隔离外部化学格式与构象工具）**：O'Boyle, N. M.; Banck, M.; James, C. A.; Morley, C.; Vandermeersch, T.; Hutchison, G. R. Open Babel: An Open Chemical Toolbox. *J. Cheminf.* **2011**, *3*, 33. https://doi.org/10.1186/1758-2946-3-33 （独立外部 `obabel` 子进程，`GPL-2.0-only`）
4. **SDF 抗锯齿矢量字形渲染**：Green, C. Improved Alpha-Tested Magnification for Vector Textures and Special Effects. In *ACM SIGGRAPH 2007 Courses*; ACM, 2007; pp 9–18. https://doi.org/10.1145/1281500.1281665
5. **IUPAC 二维化学结构与立体化学图形表示规范**：
   - Brecher, J. Graphical Representation of Stereochemical Configuration (IUPAC Recommendations 2006). *Pure Appl. Chem.* **2006**, *78* (10), 1897–1970. https://doi.org/10.1351/pac200678101897
   - Brecher, J. Graphical Representation Standards for Chemical Structure Diagrams (IUPAC Recommendations 2008). *Pure Appl. Chem.* **2008**, *80* (2), 277–410. https://doi.org/10.1351/pac200880020277
6. **跨平台窗口、GPU 与开源字形基础设施**：Qt 6（https://www.qt.io/，`LGPL-3.0-only` / `GPL-3.0-only`）、Khronos Vulkan 1.2 与 MoltenVK（https://github.com/KhronosGroup/MoltenVK，`Apache-2.0`）、DejaVu Fonts 与 Android Droid Sans Fallback。

---

## 开源协议与作者

- **开源协议**：**GNU General Public License v3.0 or later (`GPL-3.0-or-later`)**，完整正文见 [`LICENSE`](LICENSE)，第三方完整许可正文见 [`LICENSES/`](LICENSES/)，组件与独立 `obabel` 及 `jchemdraft-opsin` 边界说明见 [`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md)，二进制发版对应源码政策见 [`SOURCE-AVAILABILITY.md`](SOURCE-AVAILABILITY.md)。
- **贡献与安全报告**：见 [`CONTRIBUTING.md`](CONTRIBUTING.md) 与 [`SECURITY.md`](SECURITY.md)。
- **作者**：**Jimmy Chen**（项目介绍页：[www.hajimmy.top/jchemdraft](https://www.hajimmy.top/jchemdraft)），预印本 DOI：[10.26434/chemrxiv.15013510/v2](https://doi.org/10.26434/chemrxiv.15013510/v2)，Zenodo 软件归档：[10.5281/zenodo.25185178](https://doi.org/10.5281/zenodo.25185178)（永久总 DOI：[10.5281/zenodo.24877397](https://doi.org/10.5281/zenodo.24877397)），引用元数据见 [`CITATION.cff`](CITATION.cff)。

---

## Cite

如果 JChemDraft 对您的科研作图、课程教学或论文发表有所助益，**请优先引用 ChemRxiv 预印本论文**；如需引用特定软件发行版，亦可附注 Zenodo 软件归档记录：

**推荐优先引用（ChemRxiv Preprint v2）：**

```bibtex
@article{chen2026jchemdraft_preprint,
  author       = {Chen, Jingming},
  title        = {{JChemDraft: A Native Cross-Platform 2D Chemical Structure Editor with Instanced Vulkan SDF Rendering}},
  year         = {2026},
  journal      = {ChemRxiv},
  doi          = {10.26434/chemrxiv.15013510/v2},
  url          = {https://doi.org/10.26434/chemrxiv.15013510/v2}
}
```

**软件归档引用（Zenodo v1.0.1）：**

```bibtex
@software{chen2026jchemdraft,
  author       = {Chen, Jingming},
  title        = {{JChemDraft: Native Cross-Platform C++20 and Vulkan SDF 2D Chemical Structure Editor}},
  year         = {2026},
  publisher    = {Zenodo},
  version      = {1.0.1},
  doi          = {10.5281/zenodo.25185178},
  url          = {https://doi.org/10.5281/zenodo.25185178}
}
```

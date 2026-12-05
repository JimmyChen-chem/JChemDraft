# tools/macos — macOS 原生构建与诊断脚本

均可在 Finder 中双击运行（`.command` 会在终端执行）；输出统一写入同目录 `logs/`（运行时自动创建，可随时删除）。

| 脚本 | 用途 |
| :--- | :--- |
| `install_toolchain.command` | 一次性安装两套工具链：① Homebrew **全局开发工具链**（`/opt/homebrew`，任何项目都可直接使用）：cmake、ninja、pkgconf、Qt 6（含 `qsb`、`macdeployqt`）、MoltenVK、Vulkan Loader / Headers / `vulkaninfo`、OpenBabel 3、micromamba；② 仅供发行打包的 conda-forge 环境 `jchemdraft-mac`（同版本 Qt / OpenBabel / MoltenVK，面向 macOS 11+ 编译）。 |
| `build_native.command` | 调用 `packaging/build_macos_native.py`：编译 → 13 组回归测试 → 组装 `JChemDraft.app` → 签名校验 → 包内 `--probe-gpu` 冒烟测试 → 生成 `dist/JChemDraft-<版本>-macOS-arm64.dmg`。 |
| `run_with_log.command` | 诊断已安装的 `/Applications/JChemDraft.app`：`logs/probe_gpu.log`（显卡探测）+ `logs/run.log`（Qt/Vulkan/MoltenVK 启动日志）。反馈 macOS 显示问题时请附上这两个文件。 |
| `run_software_canvas.command` | 以 `--software-canvas` 启动（绕开 Vulkan/MoltenVK，使用 QPainter 软件画布），用于判断问题是否与显卡驱动有关。 |
| `sample_hang.command` | 程序卡死/转彩球时运行，抓取 3 秒全部线程调用栈到 `logs/sample.txt`。 |

**两套工具链的分工**：日常开发、调试或其他项目，直接用 Homebrew 全局工具链即可，例如 `cmake -S . -B build -G Ninja && cmake --build build -j && open build/JChemDraft.app`。生成**发给用户的 dmg** 必须用 `build_native.command`（即 `packaging/build_macos_native.py`）：它只使用 conda-forge 环境，并显式忽略 `/opt/homebrew`。Homebrew 的库按本机 macOS 版本编译，混进安装包会导致旧系统无法运行，打包脚本的校验步骤也会因此报错。

也可在终端直接使用：`/Applications/JChemDraft.app/Contents/MacOS/JChemDraft --probe-gpu`，
或设置环境变量 `JCHEMDRAFT_SOFTWARE_CANVAS=1` 强制软件画布。

// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "MainWindow.hpp"
#include "../core/ClipboardCodec.hpp"
#include "../core/ParallelExecutor.hpp"
#include "../core/UpdateChecker.hpp"
#include "../gpu/SdfGlyphAtlas.hpp"
#include "../gpu/VulkanDeviceSelector.hpp"

#include <QApplication>
#include <QAction>
#include <QAbstractButton>
#include <QComboBox>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QIcon>
#include <QLineEdit>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QTextEdit>
#include <QVulkanInstance>
#include <cstdlib>
#include <cstdio>
#include <functional>
#include <iostream>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(__linux__)
#include <unistd.h>
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

// Request high-performance discrete GPU VRAM on hybrid Windows laptops (NVIDIA Optimus / AMD SmartShift)
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 0x00000001;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

namespace {

void reportEnglishUi(xdc::MainWindow* window) {
    if (xdc::i18n::current() != xdc::i18n::Language::English) return;
    static const QRegularExpression cjk(QStringLiteral("[\\p{sc=Han}\\p{sc=Hiragana}\\p{sc=Katakana}\\p{sc=Hangul}\\p{sc=Bopomofo}]"));
    QSet<QString> found;
    auto check = [&](const QString& value) {
        if (cjk.match(value).hasMatch() && !found.contains(value)) {
            found.insert(value);
            qInfo().noquote() << "JCHEMDRAFT_I18N_REPORT untranslated:" << value;
        }
    };
    for (auto* action : window->findChildren<QAction*>()) {
        check(action->text());
        check(action->iconText());
        check(action->toolTip());
        check(action->statusTip());
        check(action->whatsThis());
    }
    auto widgets = window->findChildren<QWidget*>();
    widgets.prepend(window);
    for (auto* widget : widgets) {
        check(widget->windowTitle());
        check(widget->toolTip());
        check(widget->statusTip());
        check(widget->whatsThis());
        check(widget->accessibleName());
        check(widget->accessibleDescription());
        if (auto* label = qobject_cast<QLabel*>(widget)) check(label->text());
        if (auto* button = qobject_cast<QAbstractButton*>(widget)) check(button->text());
        if (auto* menu = qobject_cast<QMenu*>(widget)) check(menu->title());
        if (auto* edit = qobject_cast<QTextEdit*>(widget)) check(edit->placeholderText());
        if (auto* edit = qobject_cast<QLineEdit*>(widget)) {
            check(edit->placeholderText());
            if (!qobject_cast<QFontComboBox*>(edit->parentWidget())) check(edit->text());
        }
        if (auto* combo = qobject_cast<QComboBox*>(widget); combo && !qobject_cast<QFontComboBox*>(combo)) {
            for (int i = 0; i < combo->count(); ++i) {
                check(combo->itemText(i));
                check(combo->itemData(i, Qt::ToolTipRole).toString());
            }
        }
    }
    qInfo() << "JCHEMDRAFT_I18N_REPORT untranslated strings" << found.size()
            << "minimumSizeHint" << window->minimumSizeHint() << "sizeHint" << window->sizeHint()
            << "minimumSize" << window->minimumSize() << "window" << window->size()
            << "pristine" << window->isPristineDocument();
}

// Directory containing the running executable, resolved WITHOUT a QCoreApplication instance
// (needed because Qt must already know where its platform plugin lives while QApplication is constructed).
QString executableDirBeforeQtInit() {
#if defined(_WIN32)
    wchar_t buf[32768];
    const DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(sizeof(buf) / sizeof(buf[0])));
    if (n == 0 || n >= sizeof(buf) / sizeof(buf[0])) return {};
    return QFileInfo(QString::fromWCharArray(buf, int(n))).absolutePath();
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    QByteArray path(int(size), '\0');
    if (_NSGetExecutablePath(path.data(), &size) != 0) return {};
    return QFileInfo(QString::fromUtf8(path.constData())).canonicalPath();
#elif defined(__linux__)
    char buf[4096];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return {};
    return QFileInfo(QString::fromUtf8(buf, int(n))).absolutePath();
#else
    return {};
#endif
}

// Self-locating Qt plugin path. Some Qt builds ship patched/renamed `qt.conf` lookups (e.g. `qt6.conf`),
// which made the macOS bundle fail with "Could not find the Qt platform plugin cocoa". By pointing
// QT_PLUGIN_PATH at the folder that sits next to the executable we no longer depend on any config file.
void ensureQtPluginPathBeforeQtInit() {
    if (!qEnvironmentVariableIsEmpty("QT_PLUGIN_PATH")) return;
    const QString exeDir = executableDirBeforeQtInit();
    if (exeDir.isEmpty()) return;
    const QStringList candidates = {
        exeDir,                                                 // Windows / flat Linux layout:   <app>/platforms
        exeDir + QStringLiteral("/plugins"),                    // Linux:                          <app>/plugins/platforms
        exeDir + QStringLiteral("/../Frameworks/qt6/plugins"),  // macOS bundle:                   Contents/Frameworks/qt6/plugins
        exeDir + QStringLiteral("/../PlugIns"),                 // macOS conventional location
    };
    for (const QString& c : candidates) {
        if (QFileInfo(c + QStringLiteral("/platforms")).isDir()) {
            qputenv("QT_PLUGIN_PATH", QDir::toNativeSeparators(QDir::cleanPath(c)).toLocal8Bit());
            return;
        }
    }
}

class FileOpenForwarder : public QObject {
public:
    explicit FileOpenForwarder(std::function<void(const QString&)> fn) : fn_(std::move(fn)) {}
protected:
    bool eventFilter(QObject* obj, QEvent* e) override {
        if (e->type() == QEvent::FileOpen) {
            const QString f = static_cast<QFileOpenEvent*>(e)->file();
            if (!f.isEmpty() && fn_) fn_(f);
            return true;
        }
        return QObject::eventFilter(obj, e);
    }
private:
    std::function<void(const QString&)> fn_;
};

void configureBundledRuntimeEnvironment(const QString& appDir) {
    // External `obabel` CLI discovery and its child-process environment are configured inside
    // `IoChemBridge::runObabelCli` so the main application stays process-isolated from Open Babel.
    (void)appDir;

#if defined(__APPLE__)
    // 2a. macOS: Qt's QVulkanInstance dlopen()s the bare name "vulkan", which dyld only looks up in
    //     /usr/lib & friends -- never in Contents/Frameworks. Without this the instance silently fails
    //     ("Failed to create platform Vulkan instance") and the app falls back to the software canvas.
    //     QT_VULKAN_LIB is Qt's documented override for the loader path.
    if (qEnvironmentVariableIsEmpty("QT_VULKAN_LIB")) {
        const QStringList loaderCandidates = {
            appDir + QStringLiteral("/../Frameworks/libvulkan.1.dylib"),
            appDir + QStringLiteral("/../Frameworks/libvulkan.dylib")
            // NOT libMoltenVK.dylib: VulkanDeviceSelector talks to the linked loader, so Qt must use the same one.
        };
        for (const QString& p : loaderCandidates) {
            const QString clean = QDir::cleanPath(p);
            if (QFileInfo::exists(clean)) {
                qputenv("QT_VULKAN_LIB", QFile::encodeName(clean));
                break;
            }
        }
    }

    // 2b. macOS Apple Silicon (`JChemDraft.app`): wire bundled MoltenVK ICD (`Contents/Resources/vulkan/icd.d/MoltenVK_icd.json`)
    if (qEnvironmentVariableIsEmpty("VK_DRIVER_FILES") && qEnvironmentVariableIsEmpty("VK_ICD_FILENAMES")) {
        const QString bundledIcd = QDir::cleanPath(appDir + QStringLiteral("/../Resources/vulkan/icd.d/MoltenVK_icd.json"));
        if (QFileInfo::exists(bundledIcd)) {
            const QByteArray icdBytes = bundledIcd.toUtf8();
            qputenv("VK_DRIVER_FILES", icdBytes);
            qputenv("VK_ICD_FILENAMES", icdBytes);
        }
    }
#endif
}

} // namespace

int main(int argc, char* argv[]) {
    ensureQtPluginPathBeforeQtInit();

    // CLI headless GPU probe option (`jchemdraft --probe-gpu`) for instant diagnostics
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--probe-gpu") {
#if defined(_WIN32)
            if (AttachConsole(ATTACH_PARENT_PROCESS)) {
                std::freopen("CONOUT$", "w", stdout);
                std::freopen("CONOUT$", "w", stderr);
            }
#endif
            QCoreApplication probeApp(argc, argv);
            xdc::i18n::initialize();
            configureBundledRuntimeEnvironment(QCoreApplication::applicationDirPath());
            auto gpus = xdc::VulkanDeviceSelector::probeAvailableGpus();
            std::cout << xdc::i18n::tr("JChemDraft (jchemdraft) — 检测到 %1 个 Vulkan 物理设备：").arg(gpus.size()).toStdString() << '\n';
            for (const auto& g : gpus) {
                const QString vendor = g.vendor == xdc::GpuVendor::Other ? xdc::i18n::tr("通用")
                    : QString::fromLatin1(xdc::VulkanDeviceSelector::vendorToString(g.vendor));
                const QString strategy = g.recommendedStrategy == xdc::GpuMemoryStrategy::UnifiedZeroCopy
                    ? xdc::i18n::tr("统一内存零拷贝") : xdc::i18n::tr("独立显存限额");
                std::cout << xdc::i18n::tr("  [%1] %2 | 厂商=%3 | 策略=%4 | 统一内存=%5 | 设备本地内存 (MB)=%6")
                    .arg(g.deviceIndex).arg(QString::fromStdString(g.deviceName), vendor, strategy,
                                            g.hasUnifiedDeviceHostMemory ? xdc::i18n::tr("是") : xdc::i18n::tr("否"))
                    .arg(g.deviceLocalBytes / (1024ULL * 1024ULL)).toStdString() << '\n';
            }
            int optIdx = xdc::VulkanDeviceSelector::selectOptimalDeviceIndex(gpus, xdc::GpuPowerPreference::AutoAdaptive);
            std::cout << xdc::i18n::tr("选中的适配器编号: %1").arg(optIdx).toStdString() << '\n';
            xdc::ParallelExecutor::instance().shutdown();
            return gpus.empty() ? 1 : 0;
        }
    }

    QApplication app(argc, argv);
    xdc::ClipboardCodec::ensureNativeClipboardConvertersRegistered();
    struct AppTeardownGuard {
        ~AppTeardownGuard() {
            xdc::UpdateChecker::shutdown();
            xdc::ClipboardCodec::flushNativeClipboardPromises();
            xdc::ClipboardCodec::shutdownNativeClipboardConverters();
            xdc::ParallelExecutor::instance().shutdown();
        }
    } appTeardownGuard;
    xdc::i18n::initialize();
    xdc::SdfGlyphAtlas::ensureBundledFontsRegistered();
    app.setApplicationName("jchemdraft");
    app.setApplicationDisplayName("JChemDraft");
    app.setOrganizationName("Jimmy");
    app.setOrganizationDomain("jimmy.jchemdraft.local");
    app.setApplicationVersion(QStringLiteral(JCHEMDRAFT_VERSION_STRING));
    app.setWindowIcon(QIcon(QStringLiteral(":/icons/jchemdraft_256.png")));
    // Wayland/X11 desktops map the window to jchemdraft.desktop (chick icon in dock/taskbar)
    QGuiApplication::setDesktopFileName(QStringLiteral("jchemdraft"));

    configureBundledRuntimeEnvironment(QCoreApplication::applicationDirPath());

    // Headless conversion: `jchemdraft in.cdxml --export out.(svg|pdf|png|jpg)` renders the whole document and exits.
    {
        const QStringList a = QCoreApplication::arguments();
        const int ei = a.indexOf(QStringLiteral("--export"));
        if (ei > 0 && ei + 1 < a.size()) {
            QString inPath;
            for (int i = 1; i < a.size(); ++i) {
                if (i == ei || i == ei + 1) continue;
                if (!a[i].startsWith(QLatin1Char('-')) && QFileInfo(a[i]).isFile()) { inPath = a[i]; break; }
            }
            const QString outPath = a[ei + 1];
            xdc::ChemGraph g;
            xdc::StyleSheet st;
            xdc::PageGrid pg;
            bool ok = !inPath.isEmpty();
            if (ok) {
                if (inPath.endsWith(QStringLiteral(".cdxml"), Qt::CaseInsensitive)) {
                    ok = xdc::IoChemBridge::loadCdxml(inPath.toStdString(), g, &st, &pg);
                } else {
                    ok = xdc::IoChemBridge::loadMolfile(g, inPath.toStdString(), {280.0f, 220.0f}, st.fixedBondLengthPt);
                }
            }
            if (ok) {
                const QString lo = outPath.toLower();
                if (lo.endsWith(QStringLiteral(".svg"))) ok = xdc::IoChemBridge::exportSvg(g, st, pg, outPath.toStdString(), true);
                else if (lo.endsWith(QStringLiteral(".pdf"))) ok = xdc::IoChemBridge::exportMultiPagePdf(g, st, pg, outPath.toStdString());
                else if (lo.endsWith(QStringLiteral(".png"))) ok = xdc::IoChemBridge::exportRasterImage(g, st, outPath.toStdString(), "PNG", 300, false, true, &pg);
                else if (lo.endsWith(QStringLiteral(".jpg")) || lo.endsWith(QStringLiteral(".jpeg")))
                    ok = xdc::IoChemBridge::exportRasterImage(g, st, outPath.toStdString(), "JPG", 300, false);
                else {
                    std::cerr << "Unsupported --export output extension for '" << outPath.toStdString()
                              << "'. Supported formats: .svg, .pdf, .png, .jpg, .jpeg\n";
                    ok = false;
                }
            }
            std::cerr << (ok ? xdc::i18n::tr("已导出: %1") : xdc::i18n::tr("导出失败: %1")).arg(outPath).toStdString() << '\n';
            xdc::ParallelExecutor::instance().shutdown();
            return ok ? 0 : 2;
        }
    }

    // Ensure native update transports, clipboard converters, and multi-core worker pool drain BEFORE exit teardown
    QObject::connect(&app, &QCoreApplication::aboutToQuit, []() {
        xdc::UpdateChecker::shutdown();
        xdc::ClipboardCodec::flushNativeClipboardPromises();
        xdc::ClipboardCodec::shutdownNativeClipboardConverters();
        xdc::ParallelExecutor::instance().shutdown();
    });

    // `JCHEMDRAFT_SOFTWARE_CANVAS=1` (or `--software-canvas`) forces the QPainter canvas: an escape hatch
    // for machines whose GPU driver misbehaves, decided BEFORE any Vulkan surface exists.
    const bool forceSoftwareCanvas = qEnvironmentVariableIntValue("JCHEMDRAFT_SOFTWARE_CANVAS") != 0 ||
                                     QCoreApplication::arguments().contains(QStringLiteral("--software-canvas"));

    QVulkanInstance vkInst;
    bool vkReady = false;
    if (!forceSoftwareCanvas) {
        vkInst.setApiVersion(QVersionNumber(1, 2));
        vkReady = vkInst.create();
        if (!vkReady) {
            vkInst.setApiVersion(QVersionNumber(1, 1));
            vkReady = vkInst.create();
        }
    }
    if (!vkReady && !forceSoftwareCanvas) {
        std::cerr << xdc::i18n::tr("Vulkan 不可用（错误 %1）。将使用软件画布。").arg(vkInst.errorCode()).toStdString() << '\n';
    }

    // Each new or opened document has its own MainWindow.
    xdc::MainWindow::setSharedVulkanInstance(vkReady ? &vkInst : nullptr);
    xdc::MainWindow* firstWin = xdc::MainWindow::createDocumentWindow();
    const QStringList cliArgs = QCoreApplication::arguments();
    if (cliArgs.contains(QStringLiteral("--screenshot"))) {
        const auto size = QRegularExpression(QStringLiteral("^(\\d+)x(\\d+)$"))
                              .match(qEnvironmentVariable("JCHEMDRAFT_SCREENSHOT_SIZE"));
        if (size.hasMatch()) {
            firstWin->setWindowState(Qt::WindowNoState);
            firstWin->resize(size.captured(1).toInt(), size.captured(2).toInt());
        }
    }
    firstWin->show();
    if (qEnvironmentVariableIntValue("JCHEMDRAFT_I18N_REPORT") == 1) reportEnglishUi(firstWin);

    // Documents passed by the file manager / command line (`jchemdraft a.cdxml b.cdxml`): one window each
    for (int i = 1; i < cliArgs.size(); ++i) {
        if (cliArgs[i] == QStringLiteral("--screenshot") || cliArgs[i] == QStringLiteral("--export")) { ++i; continue; }
        if (!cliArgs[i].startsWith(QLatin1Char('-')) && QFileInfo(cliArgs[i]).isFile()) {
            xdc::MainWindow::openDocumentInBestWindow(QFileInfo(cliArgs[i]).absoluteFilePath(), firstWin);
        }
    }
    // macOS Finder double-click delivers QFileOpenEvent instead of argv
    FileOpenForwarder fileOpenForwarder([](const QString& p) {
        xdc::MainWindow::openDocumentInBestWindow(p, xdc::MainWindow::activeDocumentWindow());
    });
    app.installEventFilter(&fileOpenForwarder);

    const int shotIdx = cliArgs.indexOf(QStringLiteral("--screenshot"));
    if (shotIdx > 0 && shotIdx + 1 < cliArgs.size()) {
        const QString shotPath = cliArgs[shotIdx + 1];
        QTimer::singleShot(1500, &app, [shotPath]() {
            if (xdc::MainWindow* w = xdc::MainWindow::activeDocumentWindow()) w->grab().save(shotPath);
            QCoreApplication::quit();
        });
    } else {
        firstWin->scheduleStartupUpdateCheck();
    }

    int rc = app.exec();
    xdc::ParallelExecutor::instance().shutdown();
    return rc;
}

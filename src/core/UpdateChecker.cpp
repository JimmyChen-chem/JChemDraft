// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "UpdateChecker.hpp"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QPointer>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#elif defined(__APPLE__)
extern "C" {
typedef void (*XdcMacHttpCallback)(int ok,
                                   int httpStatus,
                                   int timedOut,
                                   int cancelled,
                                   const char* body,
                                   size_t bodyLen,
                                   const char* errorMsg,
                                   void* userData);
void* xdc_mac_http_get_async(const char* urlUtf8,
                             const char* userAgentUtf8,
                             int timeoutMs,
                             int allowHttpLoopback,
                             XdcMacHttpCallback cb,
                             void* userData);
void xdc_mac_http_cancel(void* handle);
void xdc_mac_http_release(void* handle);
}
#endif

#ifndef JCHEMDRAFT_DEFAULT_UPDATE_API_URL
#define JCHEMDRAFT_DEFAULT_UPDATE_API_URL "https://api.github.com/repos/JimmyChen-chem/JChemDraft/releases/latest"
#endif

#ifndef JCHEMDRAFT_VERSION_STRING
#define JCHEMDRAFT_VERSION_STRING "1.0.0"
#endif

namespace xdc {

namespace {

constexpr int kMaxResponseBytes = 2 * 1024 * 1024;

QSettings updateSettings() {
    return QSettings(QStringLiteral("Jimmy"), QStringLiteral("JChemDraft"));
}

bool isAllDigits(const QString& s) {
    if (s.isEmpty()) return false;
    for (QChar ch : s) {
        if (!ch.isDigit()) return false;
    }
    return true;
}

QString platformAssetSuffix() {
#if defined(_WIN32)
    return QStringLiteral("-Windows-x86_64-Setup.exe");
#elif defined(__APPLE__)
    return QStringLiteral("-macOS-arm64.dmg");
#else
    return QStringLiteral("-Linux-x86_64.tar.gz");
#endif
}

QUrl selectPlatformDownloadUrl(const QJsonArray& assets) {
    const QString suffix = platformAssetSuffix();
    for (const QJsonValue& val : assets) {
        if (!val.isObject()) continue;
        const QJsonObject obj = val.toObject();
        const QString name = obj.value(QStringLiteral("name")).toString();
        if (!name.endsWith(suffix, Qt::CaseInsensitive)) continue;
        const QUrl dlUrl(obj.value(QStringLiteral("browser_download_url")).toString().trimmed());
        if (UpdateChecker::isSafeReleaseOpenUrl(dlUrl)) return dlUrl;
    }
    return {};
}

QString trimReleaseNotesExcerpt(const QString& body) {
    QString clean = body;
    clean.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    clean = clean.trimmed();
    constexpr int kMaxChars = 1200;
    if (clean.size() > kMaxChars) {
        clean = clean.left(kMaxChars).trimmed() + QStringLiteral("\n...");
    }
    return clean;
}

#if defined(_WIN32)
QString winErrorString(DWORD err) {
    wchar_t* buf = nullptr;
    DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    HMODULE hWinHttp = GetModuleHandleW(L"winhttp.dll");
    if (hWinHttp && err >= WINHTTP_ERROR_BASE && err <= WINHTTP_ERROR_LAST) {
        flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_IGNORE_INSERTS;
    }
    const DWORD len = FormatMessageW(flags, hWinHttp, err, 0, reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    QString msg;
    if (len > 0 && buf) {
        msg = QString::fromWCharArray(buf, int(len)).trimmed();
        LocalFree(buf);
    }
    if (msg.isEmpty()) msg = QStringLiteral("WinHTTP error %1").arg(err);
    return msg;
}

struct WinHttpHandleGuard {
    HINTERNET h = nullptr;
    WinHttpHandleGuard() = default;
    explicit WinHttpHandleGuard(HINTERNET handle) : h(handle) {}
    WinHttpHandleGuard(const WinHttpHandleGuard&) = delete;
    WinHttpHandleGuard& operator=(const WinHttpHandleGuard&) = delete;
    void reset(HINTERNET handle = nullptr) {
        if (h) WinHttpCloseHandle(h);
        h = handle;
    }
    ~WinHttpHandleGuard() { reset(); }
};
#endif

bool isSemVerIdentChars(const QString& s) {
    if (s.isEmpty()) return false;
    for (QChar ch : s) {
        const ushort u = ch.unicode();
        const bool ok = (u >= '0' && u <= '9') || (u >= 'A' && u <= 'Z') ||
                        (u >= 'a' && u <= 'z') || u == '-';
        if (!ok) return false;
    }
    return true;
}

} // namespace

struct UpdateChecker::CompletionGate {
    std::mutex mutex;
    std::condition_variable cv;
    bool open = true;
    int activeNativeTasks = 0;
    std::vector<std::weak_ptr<UpdateChecker::ActiveRequest>> activeRequests;
};

std::shared_ptr<UpdateChecker::CompletionGate> UpdateChecker::completionGate() {
    static std::shared_ptr<CompletionGate> gate = std::make_shared<CompletionGate>();
    return gate;
}

struct UpdateChecker::ActiveRequest {
    struct NativeTaskGuard {
        std::shared_ptr<CompletionGate> gate;
        NativeTaskGuard() = default;
        explicit NativeTaskGuard(std::shared_ptr<CompletionGate> g) : gate(std::move(g)) {}
        NativeTaskGuard(const NativeTaskGuard&) = delete;
        NativeTaskGuard& operator=(const NativeTaskGuard&) = delete;
        NativeTaskGuard(NativeTaskGuard&& other) noexcept : gate(std::move(other.gate)) {}
        NativeTaskGuard& operator=(NativeTaskGuard&& other) noexcept {
            if (this != &other) {
                release();
                gate = std::move(other.gate);
            }
            return *this;
        }
        void release() {
            if (!gate) return;
            auto g = std::move(gate);
            {
                std::lock_guard<std::mutex> lk(g->mutex);
                if (g->activeNativeTasks > 0) --g->activeNativeTasks;
            }
            g->cv.notify_all();
        }
        ~NativeTaskGuard() { release(); }
    };

    QPointer<UpdateChecker> owner;
    QString endpointUsed;
    bool interactive = false;
    uint64_t requestId = 0;
    std::chrono::steady_clock::time_point deadline{};
    std::atomic<bool> cancelled{false};
    std::atomic<bool> completed{false};
    std::mutex handleMutex;
    QPointer<QTimer> deadlineTimer;
#if defined(_WIN32)
    HANDLE hCancelEvent = nullptr;
#elif defined(__APPLE__)
    void* macHandle = nullptr;
#else
    QPointer<QProcess> proc;
#endif

    static std::shared_ptr<CompletionGate> tryRegisterNativeTask(const std::shared_ptr<ActiveRequest>& req) {
        auto gate = UpdateChecker::completionGate();
        std::lock_guard<std::mutex> lk(gate->mutex);
        if (!gate->open) return nullptr;
        ++gate->activeNativeTasks;
        gate->activeRequests.erase(
            std::remove_if(gate->activeRequests.begin(), gate->activeRequests.end(),
                           [](const std::weak_ptr<ActiveRequest>& w) { return w.expired(); }),
            gate->activeRequests.end());
        gate->activeRequests.push_back(req);
        return gate;
    }

    static bool tryRegisterRequest(const std::shared_ptr<ActiveRequest>& req) {
        auto gate = UpdateChecker::completionGate();
        std::lock_guard<std::mutex> lk(gate->mutex);
        if (!gate->open) return false;
        gate->activeRequests.erase(
            std::remove_if(gate->activeRequests.begin(), gate->activeRequests.end(),
                           [](const std::weak_ptr<ActiveRequest>& w) { return w.expired(); }),
            gate->activeRequests.end());
        gate->activeRequests.push_back(req);
        return true;
    }

    void stopDeadlineTimerOnMainThread() {
        QPointer<QTimer> t;
        {
            std::lock_guard<std::mutex> lock(handleMutex);
            t = deadlineTimer;
            deadlineTimer.clear();
        }
        if (t && QCoreApplication::instance() && QThread::currentThread() == t->thread()) {
            t->stop();
            t->deleteLater();
        }
    }

    void cancelTransportOnly() {
        stopDeadlineTimerOnMainThread();
#if defined(_WIN32)
        std::lock_guard<std::mutex> lock(handleMutex);
        if (hCancelEvent) SetEvent(hCancelEvent);
#elif defined(__APPLE__)
        void* handleToCancel = nullptr;
        {
            std::lock_guard<std::mutex> lock(handleMutex);
            handleToCancel = macHandle;
            macHandle = nullptr;
        }
        if (handleToCancel) xdc_mac_http_cancel(handleToCancel);
#else
        QPointer<QProcess> p;
        {
            std::lock_guard<std::mutex> lock(handleMutex);
            p = proc;
        }
        if (p && QCoreApplication::instance() && QThread::currentThread() == p->thread()) {
            if (p->state() != QProcess::NotRunning) p->kill();
        }
#endif
    }

    void cancelNow() {
        cancelled.store(true, std::memory_order_release);
        cancelTransportOnly();
    }

    void releasePlatformHandle() {
#if defined(__APPLE__)
        void* handleToRelease = nullptr;
        {
            std::lock_guard<std::mutex> lock(handleMutex);
            handleToRelease = macHandle;
            macHandle = nullptr;
        }
        if (handleToRelease) xdc_mac_http_release(handleToRelease);
#endif
    }

    // Safely posts completion onto the Qt main event loop under the caller-held shared completion gate.
    static void postResultToMainThread(const std::shared_ptr<CompletionGate>& gate,
                                       const std::shared_ptr<ActiveRequest>& req,
                                       HttpFetchResult fetch) {
        if (!req || !gate) return;
        // Enforce absolute monotonic deadline for ALL completions (success or error) if an overdue result beats the QTimer.
        if (req->deadline != std::chrono::steady_clock::time_point{} &&
            std::chrono::steady_clock::now() > req->deadline) {
            fetch.ok = false;
            fetch.timedOut = true;
            fetch.body.clear();
            fetch.errorMessage = QStringLiteral("Connection timed out");
        }
        std::lock_guard<std::mutex> lk(gate->mutex);
        if (!gate->open || req->cancelled.load(std::memory_order_acquire) ||
            req->completed.load(std::memory_order_acquire)) {
            req->releasePlatformHandle();
            return;
        }
        QCoreApplication* app = QCoreApplication::instance();
        if (!app || QCoreApplication::closingDown()) {
            req->releasePlatformHandle();
            return;
        }
        QMetaObject::invokeMethod(app, [req, fetch = std::move(fetch)]() mutable {
            if (req->cancelled.load(std::memory_order_acquire) ||
                req->completed.load(std::memory_order_acquire) || !req->owner) {
                req->releasePlatformHandle();
                return;
            }
            req->owner->finishRequest(req, std::move(fetch));
        }, Qt::QueuedConnection);
    }

#if defined(_WIN32)
    struct WinHttpAsyncCtx {
        std::mutex mtx;
        DWORD lastStatus = 0;
        DWORD errorCode = 0;
        DWORD bytesAvail = 0;
        DWORD bytesRead = 0;
        HANDLE hOpEvent = nullptr;
        HANDLE hClosedEvent = nullptr;
        std::array<char, 8192> readBuf{};
        NativeTaskGuard callbackGuard;

        ~WinHttpAsyncCtx() {
            if (hOpEvent) CloseHandle(hOpEvent);
            if (hClosedEvent) CloseHandle(hClosedEvent);
        }
    };

    static void CALLBACK winHttpStatusCallback(HINTERNET /*hInternet*/,
                                               DWORD_PTR dwContext,
                                               DWORD dwInternetStatus,
                                               LPVOID lpvStatusInformation,
                                               DWORD dwStatusInformationLength) {
        if (dwContext == 0) return;
        auto* holder = reinterpret_cast<std::shared_ptr<WinHttpAsyncCtx>*>(dwContext);
        std::shared_ptr<WinHttpAsyncCtx> ctx = *holder;
        if (dwInternetStatus == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
            if (ctx && ctx->hClosedEvent) SetEvent(ctx->hClosedEvent);
            delete holder;
            return;
        }
        if (!ctx) return;

        bool signalOp = false;
        {
            std::lock_guard<std::mutex> lk(ctx->mtx);
            switch (dwInternetStatus) {
                case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
                case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
                    ctx->lastStatus = dwInternetStatus;
                    signalOp = true;
                    break;
                case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE:
                    ctx->lastStatus = dwInternetStatus;
                    ctx->bytesAvail = lpvStatusInformation ? *reinterpret_cast<const DWORD*>(lpvStatusInformation) : 0;
                    signalOp = true;
                    break;
                case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
                    ctx->lastStatus = dwInternetStatus;
                    ctx->bytesRead = dwStatusInformationLength;
                    signalOp = true;
                    break;
                case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
                    ctx->lastStatus = dwInternetStatus;
                    ctx->errorCode = lpvStatusInformation
                        ? reinterpret_cast<const WINHTTP_ASYNC_RESULT*>(lpvStatusInformation)->dwError
                        : ERROR_WINHTTP_INTERNAL_ERROR;
                    signalOp = true;
                    break;
                default:
                    break;
            }
        }
        if (signalOp && ctx->hOpEvent) SetEvent(ctx->hOpEvent);
    }
#endif
};

SemVer SemVer::parse(const QString& raw) {
    SemVer out;
    QString s = raw.trimmed();
    if (s.startsWith(QLatin1Char('v')) || s.startsWith(QLatin1Char('V'))) {
        s.remove(0, 1);
    }
    const int plusIdx = s.indexOf(QLatin1Char('+'));
    if (plusIdx >= 0) {
        const QString buildPart = s.mid(plusIdx + 1);
        if (buildPart.isEmpty()) return out;
        for (const QString& bid : buildPart.split(QLatin1Char('.'))) {
            if (!isSemVerIdentChars(bid)) return out;
        }
        s = s.left(plusIdx);
    }

    QString prePart;
    const int dashIdx = s.indexOf(QLatin1Char('-'));
    if (dashIdx >= 0) {
        prePart = s.mid(dashIdx + 1);
        s = s.left(dashIdx);
        if (prePart.isEmpty()) return out;
    }

    const QStringList coreParts = s.split(QLatin1Char('.'));
    if (coreParts.size() != 3) return out;
    for (const QString& part : coreParts) {
        if (!isAllDigits(part)) return out;
        // SemVer forbids leading zeroes on numeric core identifiers (e.g., 99.00.0).
        if (part.size() > 1 && part[0] == QLatin1Char('0')) return out;
    }

    bool okMaj = false, okMin = false, okPat = false;
    out.major = coreParts[0].toInt(&okMaj);
    out.minor = coreParts[1].toInt(&okMin);
    out.patch = coreParts[2].toInt(&okPat);
    if (!okMaj || !okMin || !okPat || out.major < 0 || out.minor < 0 || out.patch < 0) return out;

    if (!prePart.isEmpty()) {
        const QStringList preIds = prePart.split(QLatin1Char('.'));
        for (const QString& id : preIds) {
            if (!isSemVerIdentChars(id)) return SemVer{};
            if (isAllDigits(id) && id.size() > 1 && id[0] == QLatin1Char('0')) return SemVer{};
            out.prerelease.push_back(id);
        }
    }
    out.valid = true;
    return out;
}

int SemVer::compare(const SemVer& a, const SemVer& b) {
    if (a.major != b.major) return (a.major < b.major) ? -1 : 1;
    if (a.minor != b.minor) return (a.minor < b.minor) ? -1 : 1;
    if (a.patch != b.patch) return (a.patch < b.patch) ? -1 : 1;

    const bool aPre = !a.prerelease.empty();
    const bool bPre = !b.prerelease.empty();
    if (!aPre && !bPre) return 0;
    if (aPre && !bPre) return -1;
    if (!aPre && bPre) return 1;

    const size_t n = std::min(a.prerelease.size(), b.prerelease.size());
    for (size_t i = 0; i < n; ++i) {
        const QString& ia = a.prerelease[i];
        const QString& ib = b.prerelease[i];
        if (ia == ib) continue;
        const bool na = isAllDigits(ia);
        const bool nb = isAllDigits(ib);
        if (na && nb) {
            // Compare validated canonical digit strings (no leading zeroes) by length then lexical order (overflow-free).
            if (ia.size() != ib.size()) return (ia.size() < ib.size()) ? -1 : 1;
            return (ia < ib) ? -1 : 1;
        } else if (na != nb) {
            return na ? -1 : 1;
        } else {
            return (ia < ib) ? -1 : 1;
        }
    }
    if (a.prerelease.size() != b.prerelease.size()) {
        return (a.prerelease.size() < b.prerelease.size()) ? -1 : 1;
    }
    return 0;
}

QString SemVer::toString() const {
    if (!valid) return {};
    QString base = QStringLiteral("%1.%2.%3").arg(major).arg(minor).arg(patch);
    if (!prerelease.empty()) {
        base += QLatin1Char('-');
        for (size_t i = 0; i < prerelease.size(); ++i) {
            if (i > 0) base += QLatin1Char('.');
            base += prerelease[i];
        }
    }
    return base;
}

UpdateChecker::UpdateChecker(QObject* parent)
    : QObject(parent),
      currentVersion_(QStringLiteral(JCHEMDRAFT_VERSION_STRING)) {}

UpdateChecker::~UpdateChecker() {
    cancel();
}

QString UpdateChecker::defaultApiUrl() {
    return QStringLiteral(JCHEMDRAFT_DEFAULT_UPDATE_API_URL);
}

QString UpdateChecker::configuredApiUrl() {
    const QString saved = updateSettings().value(QStringLiteral("updates/apiUrl")).toString().trimmed();
    return saved.isEmpty() ? defaultApiUrl() : saved;
}

void UpdateChecker::setConfiguredApiUrl(const QString& url) {
    const QString trimmed = url.trimmed();
    auto settings = updateSettings();
    if (trimmed.isEmpty() || trimmed == defaultApiUrl()) {
        settings.remove(QStringLiteral("updates/apiUrl"));
    } else {
        settings.setValue(QStringLiteral("updates/apiUrl"), trimmed);
    }
}

QString UpdateChecker::resolveEndpointUrl(const QString& overrideUrl) {
    if (!overrideUrl.trimmed().isEmpty()) return overrideUrl.trimmed();
    const QString envUrl = qEnvironmentVariable("JCHEMDRAFT_UPDATE_URL").trimmed();
    if (!envUrl.isEmpty()) return envUrl;
    return configuredApiUrl();
}

bool UpdateChecker::isLoopbackHost(const QString& host) {
    const QString lower = host.trimmed().toLower();
    return lower == QStringLiteral("localhost") ||
           lower == QStringLiteral("127.0.0.1") ||
           lower == QStringLiteral("::1");
}

bool UpdateChecker::isValidApiEndpointUrl(const QUrl& url) {
    if (!url.isValid() || url.host().isEmpty()) return false;
    const QString scheme = url.scheme().toLower();
    if (scheme == QStringLiteral("https")) return true;
    if (scheme == QStringLiteral("http") && isLoopbackHost(url.host())) return true;
    return false;
}

bool UpdateChecker::isSafeReleaseOpenUrl(const QUrl& url) {
    return url.isValid() && !url.host().isEmpty() &&
           url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) == 0;
}

bool UpdateChecker::autoCheckEnabled() {
    return updateSettings().value(QStringLiteral("updates/autoCheck"), true).toBool();
}

void UpdateChecker::setAutoCheckEnabled(bool enabled) {
    updateSettings().setValue(QStringLiteral("updates/autoCheck"), enabled);
}

QString UpdateChecker::skippedVersion() {
    return updateSettings().value(QStringLiteral("updates/skippedVersion")).toString().trimmed();
}

void UpdateChecker::setSkippedVersion(const QString& version) {
    auto settings = updateSettings();
    const QString trimmed = version.trimmed();
    if (trimmed.isEmpty()) settings.remove(QStringLiteral("updates/skippedVersion"));
    else settings.setValue(QStringLiteral("updates/skippedVersion"), trimmed);
}

UpdateCheckResult UpdateChecker::parseReleasePayload(const QByteArray& jsonBytes,
                                                     const QString& currentVersion,
                                                     const QString& endpointUsed) {
    UpdateCheckResult res;
    res.currentVersion = currentVersion.trimmed();
    res.endpointUsed = endpointUsed;

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &err);
    if (err.error != QJsonParseError::NoError || doc.isNull()) {
        res.status = UpdateCheckStatus::ParseError;
        res.errorDetail = QStringLiteral("Invalid JSON response: %1").arg(err.errorString());
        return res;
    }

    QJsonObject releaseObj;
    if (doc.isObject()) {
        releaseObj = doc.object();
    } else if (doc.isArray()) {
        SemVer bestVer;
        for (const QJsonValue& v : doc.array()) {
            if (!v.isObject()) continue;
            const QJsonObject cand = v.toObject();
            if (cand.value(QStringLiteral("draft")).toBool(false)) continue;
            if (cand.value(QStringLiteral("prerelease")).toBool(false)) continue;
            QString candTag = cand.value(QStringLiteral("tag_name")).toString().trimmed();
            if (candTag.isEmpty()) candTag = cand.value(QStringLiteral("name")).toString().trimmed();
            const SemVer candVer = SemVer::parse(candTag);
            // Exclude invalid tags AND parsed SemVer prereleases (even if JSON omitted prerelease=true).
            if (!candVer.valid || !candVer.prerelease.empty()) continue;
            if (!bestVer.valid || SemVer::compare(candVer, bestVer) > 0) {
                bestVer = candVer;
                releaseObj = cand;
            }
        }
    }

    if (releaseObj.isEmpty()) {
        res.status = UpdateCheckStatus::ParseError;
        res.errorDetail = QStringLiteral("No published release entry found in API response");
        return res;
    }

    if (releaseObj.value(QStringLiteral("draft")).toBool(false) ||
        releaseObj.value(QStringLiteral("prerelease")).toBool(false)) {
        res.status = UpdateCheckStatus::UpToDate;
        res.latestVersion = res.currentVersion;
        return res;
    }

    QString tagName = releaseObj.value(QStringLiteral("tag_name")).toString().trimmed();
    if (tagName.isEmpty()) tagName = releaseObj.value(QStringLiteral("name")).toString().trimmed();
    const SemVer latestVer = SemVer::parse(tagName);
    const SemVer curVer = SemVer::parse(res.currentVersion);
    if (!latestVer.valid || !curVer.valid) {
        res.status = UpdateCheckStatus::ParseError;
        res.errorDetail = QStringLiteral("Unrecognized release version tag: %1").arg(tagName);
        return res;
    }
    if (!latestVer.prerelease.empty()) {
        res.status = UpdateCheckStatus::UpToDate;
        res.latestVersion = res.currentVersion;
        return res;
    }

    res.latestVersion = latestVer.toString();
    res.releaseTitle = releaseObj.value(QStringLiteral("name")).toString().trimmed();
    if (res.releaseTitle.isEmpty()) res.releaseTitle = tagName;
    res.releaseNotes = trimReleaseNotesExcerpt(releaseObj.value(QStringLiteral("body")).toString());
    res.publishedAt = releaseObj.value(QStringLiteral("published_at")).toString().left(10);

    const QUrl htmlUrl(releaseObj.value(QStringLiteral("html_url")).toString().trimmed());
    if (isSafeReleaseOpenUrl(htmlUrl)) {
        res.releasePageUrl = htmlUrl;
    }
    res.directDownloadUrl = selectPlatformDownloadUrl(releaseObj.value(QStringLiteral("assets")).toArray());

    res.status = (SemVer::compare(latestVer, curVer) > 0)
                     ? UpdateCheckStatus::UpdateAvailable
                     : UpdateCheckStatus::UpToDate;
    return res;
}

void UpdateChecker::cancel() {
    cancelledThroughId_ = nextRequestId_;
    if (activeReq_) {
        activeReq_->cancelNow();
        activeReq_.reset();
    }
    inFlight_ = false;
}

void UpdateChecker::shutdown() {
    std::vector<std::shared_ptr<ActiveRequest>> toCancel;
    auto gate = completionGate();
    {
        std::unique_lock<std::mutex> lk(gate->mutex);
        gate->open = false;
        for (const auto& wp : gate->activeRequests) {
            if (auto sp = wp.lock()) toCancel.push_back(std::move(sp));
        }
        gate->activeRequests.clear();
    }
    for (const auto& req : toCancel) {
        req->cancelNow();
    }
    {
        std::unique_lock<std::mutex> lk(gate->mutex);
        gate->cv.wait_for(lk, std::chrono::milliseconds(3000), [&]() {
            return gate->activeNativeTasks == 0;
        });
    }
}

uint64_t UpdateChecker::checkForUpdates(bool interactive, const QString& endpointOverride) {
    const QString endpointStr = resolveEndpointUrl(endpointOverride);
    if (inFlight_ && activeReq_) {
        if (activeReq_->endpointUsed == endpointStr) {
            if (interactive) activeReq_->interactive = true;
            return activeReq_->requestId;
        }
        // Never allow a delayed background startup check to cancel an active user-initiated check.
        if (!interactive && activeReq_->interactive) {
            return 0;
        }
        cancel();
    }

    const uint64_t reqId = ++nextRequestId_;
    const QUrl url(endpointStr);
    if (!isValidApiEndpointUrl(url)) {
        UpdateCheckResult bad;
        bad.status = UpdateCheckStatus::InvalidEndpoint;
        bad.currentVersion = currentVersion_;
        bad.endpointUsed = endpointStr;
        bad.interactive = interactive;
        bad.requestId = reqId;
        bad.errorDetail = QStringLiteral("Invalid update API URL (HTTPS required): %1").arg(endpointStr);
        QPointer<UpdateChecker> self(this);
        QMetaObject::invokeMethod(this, [self, bad, reqId]() {
            if (self && self->nextRequestId_ == reqId && reqId > self->cancelledThroughId_) {
                emit self->checkFinished(bad);
            }
        }, Qt::QueuedConnection);
        return reqId;
    }

    const int timeoutMs = std::clamp(timeoutMs_, 50, 60000);
    auto req = std::make_shared<ActiveRequest>();
    req->owner = this;
    req->endpointUsed = endpointStr;
    req->interactive = interactive;
    req->requestId = reqId;
    req->deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    if (!ActiveRequest::tryRegisterRequest(req)) {
        return 0;
    }
    inFlight_ = true;
    activeReq_ = req;

    QPointer<UpdateChecker> self(this);
    emit checkStarted(interactive);
    if (!self || activeReq_ != req || req->cancelled.load(std::memory_order_acquire)) {
        return 0;
    }

    const QString userAgent = QStringLiteral("JChemDraft/%1").arg(currentVersion_);

    // Single monotonic wall-clock deadline per request across all transports (including test transports).
    auto* deadlineTimer = new QTimer(this);
    deadlineTimer->setSingleShot(true);
    deadlineTimer->setTimerType(Qt::PreciseTimer);
    {
        std::lock_guard<std::mutex> lk(req->handleMutex);
        req->deadlineTimer = deadlineTimer;
    }
    connect(deadlineTimer, &QTimer::timeout, this, [this, req]() {
        if (!req || req->cancelled.load(std::memory_order_acquire) ||
            req->completed.load(std::memory_order_acquire)) {
            return;
        }
        HttpFetchResult timedOut;
        timedOut.ok = false;
        timedOut.timedOut = true;
        timedOut.errorMessage = QStringLiteral("Connection timed out");
        finishRequest(req, std::move(timedOut));
    });
    deadlineTimer->start(timeoutMs);

    if (customTransport_) {
        auto gate = completionGate();
        customTransport_(url, userAgent, timeoutMs, [gate, req](HttpFetchResult fetch) {
            ActiveRequest::postResultToMainThread(gate, req, std::move(fetch));
        });
        return reqId;
    }

    dispatchNativeTransport(req, url, userAgent, timeoutMs);
    return reqId;
}

void UpdateChecker::finishRequest(const std::shared_ptr<ActiveRequest>& req, HttpFetchResult fetch) {
    if (!req || req->cancelled.load(std::memory_order_acquire) || req->completed.exchange(true)) {
        if (req) req->releasePlatformHandle();
        return;
    }
    if (req->deadline != std::chrono::steady_clock::time_point{} &&
        std::chrono::steady_clock::now() > req->deadline) {
        fetch.ok = false;
        fetch.timedOut = true;
        fetch.body.clear();
        fetch.errorMessage = QStringLiteral("Connection timed out");
    }
    req->stopDeadlineTimerOnMainThread();
    if (!fetch.ok && fetch.timedOut) {
        // Deadline elapsed: abort any still-running underlying transport immediately.
        req->cancelTransportOnly();
    } else {
        req->releasePlatformHandle();
    }
    if (activeReq_ == req) {
        activeReq_.reset();
        inFlight_ = false;
    }

    UpdateCheckResult res;
    res.currentVersion = currentVersion_;
    res.endpointUsed = req->endpointUsed;
    res.httpStatus = fetch.httpStatus;
    res.interactive = req->interactive;
    res.requestId = req->requestId;

    if (!fetch.ok) {
        res.status = fetch.timedOut ? UpdateCheckStatus::TimedOut : UpdateCheckStatus::NetworkError;
        res.errorDetail = fetch.errorMessage;
        emit checkFinished(res);
        return;
    }

    if (fetch.httpStatus < 200 || fetch.httpStatus >= 300) {
        res.status = UpdateCheckStatus::NetworkError;
        res.errorDetail = QStringLiteral("HTTP %1").arg(fetch.httpStatus);
        emit checkFinished(res);
        return;
    }

    res = parseReleasePayload(fetch.body, currentVersion_, req->endpointUsed);
    res.httpStatus = fetch.httpStatus;
    res.interactive = req->interactive;
    res.requestId = req->requestId;
    emit checkFinished(res);
}

void UpdateChecker::dispatchNativeTransport(const std::shared_ptr<ActiveRequest>& req,
                                            const QUrl& url,
                                            const QString& userAgent,
                                            int timeoutMs) {
    const bool allowHttpLoopback =
        url.scheme().compare(QStringLiteral("http"), Qt::CaseInsensitive) == 0 && isLoopbackHost(url.host());

#if defined(_WIN32)
    (void)timeoutMs;
    auto gate = ActiveRequest::tryRegisterNativeTask(req);
    if (!gate) return;

    // Async WinHTTP on a dedicated worker waiting on [opEvent, cancelEvent] under one monotonic deadline.
    // The worker and callback context own strong shared_ptr<CompletionGate> refs so shutdown teardown never races.
    try {
        std::thread([gate, req, url, userAgent, allowHttpLoopback]() {
            ActiveRequest::NativeTaskGuard taskGuard(gate);
            HttpFetchResult out;
            const auto deadline = req->deadline;
            auto remainingMs = [&]() -> int {
                auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
                    deadline - std::chrono::steady_clock::now()).count();
                return static_cast<int>(rem);
            };

            auto isStopped = [&]() -> bool {
                return req->cancelled.load(std::memory_order_acquire) ||
                       req->completed.load(std::memory_order_acquire);
            };
            if (isStopped()) return;

            HANDLE hCancelEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (!hCancelEvent) {
                out.errorMessage = winErrorString(GetLastError());
                ActiveRequest::postResultToMainThread(gate, req, std::move(out));
                return;
            }
            {
                std::lock_guard<std::mutex> lk(req->handleMutex);
                req->hCancelEvent = hCancelEvent;
                if (isStopped()) SetEvent(hCancelEvent);
            }
            struct CancelEventCleanup {
                std::shared_ptr<ActiveRequest> r;
                HANDLE h = nullptr;
                ~CancelEventCleanup() {
                    {
                        std::lock_guard<std::mutex> lk(r->handleMutex);
                        r->hCancelEvent = nullptr;
                    }
                    if (h) CloseHandle(h);
                }
            } cancelCleanup{req, hCancelEvent};

            const std::wstring wUa = userAgent.toStdWString();
            WinHttpHandleGuard hSession(WinHttpOpen(wUa.c_str(),
                                                    WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                                    WINHTTP_NO_PROXY_NAME,
                                                    WINHTTP_NO_PROXY_BYPASS,
                                                    WINHTTP_FLAG_ASYNC));
            if (!hSession.h) {
                hSession.reset(WinHttpOpen(wUa.c_str(),
                                           WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                           WINHTTP_NO_PROXY_NAME,
                                           WINHTTP_NO_PROXY_BYPASS,
                                           WINHTTP_FLAG_ASYNC));
            }
            if (!hSession.h) {
                out.errorMessage = winErrorString(GetLastError());
                ActiveRequest::postResultToMainThread(gate, req, std::move(out));
                return;
            }

            const int initRem = std::max(1, remainingMs());
            WinHttpSetTimeouts(hSession.h, initRem, initRem, initRem, initRem);

            const std::wstring wHost = url.host().toStdWString();
            const INTERNET_PORT port = static_cast<INTERNET_PORT>(
                url.port(allowHttpLoopback ? INTERNET_DEFAULT_HTTP_PORT : INTERNET_DEFAULT_HTTPS_PORT));
            WinHttpHandleGuard hConnect(WinHttpConnect(hSession.h, wHost.c_str(), port, 0));
            if (!hConnect.h) {
                DWORD err = GetLastError();
                out.timedOut = (err == ERROR_WINHTTP_TIMEOUT) || (remainingMs() <= 0);
                out.errorMessage = winErrorString(err);
            } else if (!isStopped()) {
                QString pathAndQuery = url.path(QUrl::FullyEncoded);
                if (pathAndQuery.isEmpty()) pathAndQuery = QStringLiteral("/");
                if (url.hasQuery()) pathAndQuery += QLatin1Char('?') + url.query(QUrl::FullyEncoded);
                const std::wstring wPath = pathAndQuery.toStdWString();
                const DWORD reqFlags = allowHttpLoopback ? 0 : WINHTTP_FLAG_SECURE;

                WinHttpHandleGuard hRequest(WinHttpOpenRequest(hConnect.h, L"GET", wPath.c_str(), nullptr,
                                                               WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, reqFlags));
                if (!hRequest.h) {
                    DWORD err = GetLastError();
                    out.timedOut = (err == ERROR_WINHTTP_TIMEOUT) || (remainingMs() <= 0);
                    out.errorMessage = winErrorString(err);
                } else {
                    DWORD redirPolicy = allowHttpLoopback
                                            ? WINHTTP_OPTION_REDIRECT_POLICY_NEVER
                                            : WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
                    WinHttpSetOption(hRequest.h, WINHTTP_OPTION_REDIRECT_POLICY, &redirPolicy, sizeof(redirPolicy));

                    auto ctx = std::make_shared<ActiveRequest::WinHttpAsyncCtx>();
                    ctx->hOpEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                    ctx->hClosedEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                    auto* ctxHolder = new std::shared_ptr<ActiveRequest::WinHttpAsyncCtx>(ctx);
                    const DWORD_PTR ctxVal = reinterpret_cast<DWORD_PTR>(ctxHolder);
                    bool callbackArmed = false;

                    if (ctx->hOpEvent && ctx->hClosedEvent &&
                        WinHttpSetOption(hRequest.h, WINHTTP_OPTION_CONTEXT_VALUE, const_cast<DWORD_PTR*>(&ctxVal),
                                         sizeof(ctxVal)) &&
                        WinHttpSetStatusCallback(hRequest.h, &ActiveRequest::winHttpStatusCallback,
                                                 WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES,
                                                 0) != WINHTTP_INVALID_STATUS_CALLBACK) {
                        callbackArmed = true;
                        // Keep gate activeNativeTasks elevated until HANDLE_CLOSING releases ctxHolder too.
                        {
                            std::lock_guard<std::mutex> glk(gate->mutex);
                            ++gate->activeNativeTasks;
                        }
                        ctx->callbackGuard = ActiveRequest::NativeTaskGuard(gate);
                    } else {
                        delete ctxHolder;
                        ctxHolder = nullptr;
                    }

                    auto waitForCompletion = [&](DWORD expectedStatus) -> bool {
                        const int rem = remainingMs();
                        if (rem <= 0) {
                            out.timedOut = true;
                            out.errorMessage = QStringLiteral("Connection timed out");
                            return false;
                        }
                        HANDLE handles[2] = {ctx->hOpEvent, hCancelEvent};
                        const DWORD wr = WaitForMultipleObjects(2, handles, FALSE, static_cast<DWORD>(rem));
                        if (wr == WAIT_TIMEOUT) {
                            out.timedOut = true;
                            out.errorMessage = QStringLiteral("Connection timed out");
                            return false;
                        }
                        if (wr != WAIT_OBJECT_0) {
                            return false; // Cancelled or wait error
                        }
                        DWORD status = 0;
                        DWORD err = 0;
                        {
                            std::lock_guard<std::mutex> lk(ctx->mtx);
                            status = ctx->lastStatus;
                            err = ctx->errorCode;
                        }
                        if (status == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR) {
                            out.timedOut = (err == ERROR_WINHTTP_TIMEOUT) || (remainingMs() <= 0);
                            out.errorMessage = winErrorString(err);
                            return false;
                        }
                        if (status != expectedStatus) {
                            out.errorMessage = QStringLiteral("Unexpected WinHTTP async state %1").arg(status);
                            return false;
                        }
                        return true;
                    };

                    if (!callbackArmed) {
                        out.errorMessage = winErrorString(GetLastError());
                    } else {
                        const int remSend = remainingMs();
                        if (remSend <= 0) {
                            out.timedOut = true;
                            out.errorMessage = QStringLiteral("Connection timed out");
                        } else {
                            WinHttpSetTimeouts(hRequest.h, remSend, remSend, remSend, remSend);
                            const std::wstring hdrs =
                                L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28\r\n";
                            ResetEvent(ctx->hOpEvent);
                            bool okPhase = WinHttpSendRequest(hRequest.h, hdrs.c_str(), DWORD(hdrs.size()),
                                                              WINHTTP_NO_REQUEST_DATA, 0, 0, ctxVal) != FALSE;
                            if (!okPhase) {
                                DWORD err = GetLastError();
                                out.timedOut = (err == ERROR_WINHTTP_TIMEOUT) || (remainingMs() <= 0);
                                out.errorMessage = winErrorString(err);
                            } else if (waitForCompletion(WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE)) {
                                const int remRecv = remainingMs();
                                if (remRecv <= 0) {
                                    out.timedOut = true;
                                    out.errorMessage = QStringLiteral("Connection timed out");
                                } else {
                                    WinHttpSetTimeouts(hRequest.h, remRecv, remRecv, remRecv, remRecv);
                                    ResetEvent(ctx->hOpEvent);
                                    if (!WinHttpReceiveResponse(hRequest.h, nullptr)) {
                                        DWORD err = GetLastError();
                                        out.timedOut = (err == ERROR_WINHTTP_TIMEOUT) || (remainingMs() <= 0);
                                        out.errorMessage = winErrorString(err);
                                    } else if (waitForCompletion(WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE)) {
                                        DWORD statusCode = 0;
                                        DWORD statusSize = sizeof(statusCode);
                                        WinHttpQueryHeaders(hRequest.h,
                                                            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                                            WINHTTP_HEADER_NAME_BY_INDEX,
                                                            &statusCode,
                                                            &statusSize,
                                                            WINHTTP_NO_HEADER_INDEX);
                                        out.httpStatus = int(statusCode);

                                        bool okRead = true;
                                        while (!isStopped()) {
                                            const int remRead = remainingMs();
                                            if (remRead <= 0) {
                                                out.timedOut = true;
                                                out.errorMessage = QStringLiteral("Connection timed out");
                                                okRead = false;
                                                break;
                                            }
                                            WinHttpSetTimeouts(hRequest.h, remRead, remRead, remRead, remRead);
                                            ResetEvent(ctx->hOpEvent);
                                            if (!WinHttpQueryDataAvailable(hRequest.h, nullptr)) {
                                                DWORD err = GetLastError();
                                                out.timedOut = (err == ERROR_WINHTTP_TIMEOUT) || (remainingMs() <= 0);
                                                out.errorMessage = winErrorString(err);
                                                okRead = false;
                                                break;
                                            }
                                            if (!waitForCompletion(WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE)) {
                                                okRead = false;
                                                break;
                                            }
                                            DWORD avail = 0;
                                            {
                                                std::lock_guard<std::mutex> lk(ctx->mtx);
                                                avail = ctx->bytesAvail;
                                            }
                                            if (avail == 0) break;
                                            const DWORD chunk = std::min<DWORD>(avail, DWORD(ctx->readBuf.size()));
                                            if (out.body.size() + int(chunk) > kMaxResponseBytes) {
                                                out.errorMessage = QStringLiteral("Response payload exceeds 2 MiB limit");
                                                okRead = false;
                                                break;
                                            }
                                            ResetEvent(ctx->hOpEvent);
                                            if (!WinHttpReadData(hRequest.h, ctx->readBuf.data(), chunk, nullptr)) {
                                                DWORD err = GetLastError();
                                                out.timedOut = (err == ERROR_WINHTTP_TIMEOUT) || (remainingMs() <= 0);
                                                out.errorMessage = winErrorString(err);
                                                okRead = false;
                                                break;
                                            }
                                            if (!waitForCompletion(WINHTTP_CALLBACK_STATUS_READ_COMPLETE)) {
                                                okRead = false;
                                                break;
                                            }
                                            DWORD readBytes = 0;
                                            {
                                                std::lock_guard<std::mutex> lk(ctx->mtx);
                                                readBytes = std::min<DWORD>(ctx->bytesRead, chunk);
                                            }
                                            if (readBytes > 0) {
                                                out.body.append(ctx->readBuf.data(), int(readBytes));
                                            }
                                        }
                                        out.ok = okRead && !isStopped();
                                    }
                                }
                            }
                        }
                    }

                    hRequest.reset();
                    if (callbackArmed && ctx->hClosedEvent) {
                        WaitForSingleObject(ctx->hClosedEvent, 1000);
                    }
                }
            }
            // hConnect & hSession close unconditionally via WinHttpHandleGuard RAII.
            ActiveRequest::postResultToMainThread(gate, req, std::move(out));
        }).detach();
    } catch (...) {
        ActiveRequest::NativeTaskGuard rollback(gate);
        HttpFetchResult err;
        err.errorMessage = QStringLiteral("Failed to spawn Windows HTTP worker thread");
        ActiveRequest::postResultToMainThread(gate, req, std::move(err));
    }

#elif defined(__APPLE__)
    auto gate = ActiveRequest::tryRegisterNativeTask(req);
    if (!gate) return;
    struct MacBridgeCtx {
        std::shared_ptr<CompletionGate> gate;
        std::shared_ptr<ActiveRequest> req;
        ActiveRequest::NativeTaskGuard taskGuard;
    };
    auto* ctx = new MacBridgeCtx{gate, req, ActiveRequest::NativeTaskGuard(gate)};
    auto cb = [](int ok, int httpStatus, int timedOut, int cancelled, const char* body, size_t bodyLen,
                 const char* errorMsg, void* userData) {
        std::unique_ptr<MacBridgeCtx> holder(static_cast<MacBridgeCtx*>(userData));
        if (!holder || !holder->req || !holder->gate || cancelled != 0) return;
        auto gatePtr = holder->gate;
        auto reqPtr = holder->req;
        HttpFetchResult res;
        res.ok = (ok != 0);
        res.httpStatus = httpStatus;
        res.timedOut = (timedOut != 0);
        if (body && bodyLen > 0) res.body = QByteArray(body, qsizetype(bodyLen));
        if (errorMsg && errorMsg[0] != '\0') res.errorMessage = QString::fromUtf8(errorMsg);
        ActiveRequest::postResultToMainThread(gatePtr, reqPtr, std::move(res));
    };

    const QByteArray urlUtf8 = url.toEncoded();
    const QByteArray uaUtf8 = userAgent.toUtf8();
    void* handle = xdc_mac_http_get_async(urlUtf8.constData(),
                                          uaUtf8.constData(),
                                          timeoutMs,
                                          allowHttpLoopback ? 1 : 0,
                                          cb,
                                          ctx);
    if (handle) {
        bool cancelImmediately = false;
        {
            std::lock_guard<std::mutex> lock(req->handleMutex);
            if (req->cancelled.load(std::memory_order_acquire) ||
                req->completed.load(std::memory_order_acquire)) {
                cancelImmediately = true;
            } else {
                req->macHandle = handle;
            }
        }
        if (cancelImmediately) xdc_mac_http_cancel(handle);
    }

#else
    const QString curlBin = QStandardPaths::findExecutable(QStringLiteral("curl"));
    const QString pyBin = curlBin.isEmpty() ? QStandardPaths::findExecutable(QStringLiteral("python3")) : QString();
    if (curlBin.isEmpty() && pyBin.isEmpty()) {
        HttpFetchResult err;
        err.errorMessage = QStringLiteral("Neither curl nor python3 was found in PATH");
        QPointer<UpdateChecker> self(this);
        QMetaObject::invokeMethod(this, [self, req, err = std::move(err)]() mutable {
            if (self) self->finishRequest(req, std::move(err));
        }, Qt::QueuedConnection);
        return;
    }

    auto* proc = new QProcess(this);
    {
        std::lock_guard<std::mutex> lock(req->handleMutex);
        req->proc = proc;
    }

    auto stdoutBuf = std::make_shared<QByteArray>();
    auto stderrBuf = std::make_shared<QByteArray>();
    auto oversized = std::make_shared<bool>(false);

    connect(proc, &QProcess::readyReadStandardOutput, this, [proc, stdoutBuf, oversized]() {
        const QByteArray chunk = proc->readAllStandardOutput();
        if (stdoutBuf->size() + chunk.size() > kMaxResponseBytes + 64) {
            *oversized = true;
            proc->kill();
            return;
        }
        stdoutBuf->append(chunk);
    });
    connect(proc, &QProcess::readyReadStandardError, this, [proc, stderrBuf]() {
        const QByteArray chunk = proc->readAllStandardError();
        if (stderrBuf->size() < 16384) stderrBuf->append(chunk.left(16384 - stderrBuf->size()));
    });

    const bool usingCurl = !curlBin.isEmpty();
    connect(proc, &QProcess::finished, this,
            [this, req, proc, stdoutBuf, stderrBuf, oversized, usingCurl](
                int exitCode, QProcess::ExitStatus exitStatus) {
        proc->deleteLater();

        HttpFetchResult out;
        if (*oversized) {
            out.errorMessage = QStringLiteral("Response payload exceeds 2 MiB limit");
            finishRequest(req, std::move(out));
            return;
        }
        if (exitStatus != QProcess::NormalExit || exitCode != 0) {
            out.timedOut = (usingCurl && exitCode == 28) ||
                           QString::fromUtf8(*stderrBuf).contains(QStringLiteral("timed out"), Qt::CaseInsensitive);
            QString errTxt = QString::fromUtf8(*stderrBuf).trimmed();
            if (errTxt.isEmpty()) errTxt = QStringLiteral("Transport exited with status %1").arg(exitCode);
            out.errorMessage = errTxt;
            finishRequest(req, std::move(out));
            return;
        }

        const int nl = stdoutBuf->lastIndexOf('\n');
        if (nl < 0) {
            out.errorMessage = QStringLiteral("Malformed HTTP status trailer");
            finishRequest(req, std::move(out));
            return;
        }
        bool okCode = false;
        const int code = QString::fromLatin1(stdoutBuf->mid(nl + 1).trimmed()).toInt(&okCode);
        if (!okCode) {
            out.errorMessage = QStringLiteral("Unreadable HTTP status code");
            finishRequest(req, std::move(out));
            return;
        }
        out.ok = true;
        out.httpStatus = code;
        out.body = stdoutBuf->left(nl);
        finishRequest(req, std::move(out));
    }, Qt::QueuedConnection);

    connect(proc, &QProcess::errorOccurred, this, [this, req, proc](QProcess::ProcessError pe) {
        if (pe == QProcess::FailedToStart) {
            proc->deleteLater();
            HttpFetchResult out;
            out.errorMessage = proc->errorString();
            finishRequest(req, std::move(out));
        }
    }, Qt::QueuedConnection);

    const int sec = std::max(1, (timeoutMs + 999) / 1000);
    if (usingCurl) {
        QStringList args = {
            QStringLiteral("--disable"),
            QStringLiteral("--silent"),
            QStringLiteral("--show-error"),
            QStringLiteral("--connect-timeout"), QString::number(std::min(sec, 8)),
            QStringLiteral("--max-time"), QString::number(sec),
            QStringLiteral("--max-filesize"), QString::number(kMaxResponseBytes),
        };
        if (allowHttpLoopback) {
            args << QStringLiteral("--proto") << QStringLiteral("=http")
                 << QStringLiteral("--max-redirs") << QStringLiteral("0");
        } else {
            args << QStringLiteral("--location")
                 << QStringLiteral("--max-redirs") << QStringLiteral("5")
                 << QStringLiteral("--proto") << QStringLiteral("=https")
                 << QStringLiteral("--proto-redir") << QStringLiteral("=https");
        }
        args << QStringLiteral("-H") << QStringLiteral("Accept: application/vnd.github+json")
             << QStringLiteral("-H") << QStringLiteral("X-GitHub-Api-Version: 2022-11-28")
             << QStringLiteral("-A") << userAgent
             << QStringLiteral("--write-out") << QStringLiteral("\n%{http_code}")
             << QStringLiteral("--")
             << QString::fromLatin1(url.toEncoded());
        proc->start(curlBin, args);
    } else {
        const QString pyScript = QStringLiteral(
            "import sys, urllib.request, urllib.error, urllib.parse, socket\n"
            "url, ua, timeout_s, allow_http = sys.argv[1], sys.argv[2], float(sys.argv[3]), sys.argv[4] == '1'\n"
            "class SafeRedir(urllib.request.HTTPRedirectHandler):\n"
            "    def redirect_request(self, req, fp, code, msg, headers, newurl):\n"
            "        if allow_http:\n"
            "            raise urllib.error.URLError('Redirects disabled for loopback HTTP')\n"
            "        p = urllib.parse.urlparse(newurl)\n"
            "        if p.scheme != 'https':\n"
            "            raise urllib.error.URLError('Blocked insecure redirect')\n"
            "        return super().redirect_request(req, fp, code, msg, headers, newurl)\n"
            "opener = urllib.request.build_opener(SafeRedir)\n"
            "req = urllib.request.Request(url, headers={'Accept':'application/vnd.github+json','X-GitHub-Api-Version':'2022-11-28','User-Agent':ua})\n"
            "try:\n"
            "    with opener.open(req, timeout=timeout_s) as r:\n"
            "        data = r.read(2*1024*1024 + 1)\n"
            "        if len(data) > 2*1024*1024: sys.stderr.write('Payload too large'); sys.exit(2)\n"
            "        sys.stdout.buffer.write(data + b'\\n' + str(r.status).encode())\n"
            "except urllib.error.HTTPError as e:\n"
            "    sys.stdout.buffer.write(e.read(65536) + b'\\n' + str(e.code).encode())\n"
            "except (socket.timeout, TimeoutError) as e:\n"
            "    sys.stderr.write('timed out: ' + str(e)); sys.exit(28)\n"
            "except Exception as e:\n"
            "    sys.stderr.write(str(e)); sys.exit(1)\n");
        const QStringList args = {
            QStringLiteral("-I"),
            QStringLiteral("-c"), pyScript,
            QString::fromLatin1(url.toEncoded()),
            userAgent,
            QString::number(sec),
            allowHttpLoopback ? QStringLiteral("1") : QStringLiteral("0")
        };
        proc->start(pyBin, args);
    }
#endif
}

} // namespace xdc

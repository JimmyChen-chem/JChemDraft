// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QUrl>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace xdc {

struct SemVer {
    int major = 0;
    int minor = 0;
    int patch = 0;
    std::vector<QString> prerelease;
    bool valid = false;

    static SemVer parse(const QString& raw);
    static int compare(const SemVer& a, const SemVer& b);
    QString toString() const;
};

enum class UpdateCheckStatus {
    UpToDate,
    UpdateAvailable,
    TimedOut,
    NetworkError,
    InvalidEndpoint,
    ParseError
};

struct UpdateCheckResult {
    UpdateCheckStatus status = UpdateCheckStatus::NetworkError;
    QString currentVersion;
    QString latestVersion;
    QString releaseTitle;
    QString releaseNotes;
    QString publishedAt;
    QUrl releasePageUrl;
    QUrl directDownloadUrl;
    QString endpointUsed;
    QString errorDetail;
    int httpStatus = 0;
    bool interactive = false;
    uint64_t requestId = 0;
};

struct HttpFetchResult {
    bool ok = false;
    bool timedOut = false;
    int httpStatus = 0;
    QByteArray body;
    QString errorMessage;
};

class UpdateChecker : public QObject {
    Q_OBJECT
public:
    using TransportFn = std::function<void(const QUrl& url,
                                           const QString& userAgent,
                                           int timeoutMs,
                                           std::function<void(HttpFetchResult)> done)>;

    explicit UpdateChecker(QObject* parent = nullptr);
    ~UpdateChecker() override;

    static QString defaultApiUrl();
    static QString configuredApiUrl();
    static void setConfiguredApiUrl(const QString& url);
    static QString resolveEndpointUrl(const QString& overrideUrl = {});
    static bool isValidApiEndpointUrl(const QUrl& url);
    static bool isLoopbackHost(const QString& host);
    static bool isSafeReleaseOpenUrl(const QUrl& url);

    static bool autoCheckEnabled();
    static void setAutoCheckEnabled(bool enabled);
    static QString skippedVersion();
    static void setSkippedVersion(const QString& version);

    static UpdateCheckResult parseReleasePayload(const QByteArray& jsonBytes,
                                                 const QString& currentVersion,
                                                 const QString& endpointUsed = {});

    void setCurrentVersion(const QString& version) { currentVersion_ = version; }
    QString currentVersion() const { return currentVersion_; }
    void setTimeoutMs(int timeoutMs) { timeoutMs_ = timeoutMs; }
    void setTransportForTesting(TransportFn fn) { customTransport_ = std::move(fn); }

    bool isChecking() const { return inFlight_; }
    uint64_t checkForUpdates(bool interactive, const QString& endpointOverride = {});
    void cancel();
    static void shutdown();

signals:
    void checkStarted(bool interactive);
    void checkFinished(const xdc::UpdateCheckResult& result);

private:
    struct ActiveRequest;
    struct CompletionGate;
    static std::shared_ptr<CompletionGate> completionGate();
    void finishRequest(const std::shared_ptr<ActiveRequest>& req, HttpFetchResult fetch);
    void dispatchNativeTransport(const std::shared_ptr<ActiveRequest>& req,
                                 const QUrl& url,
                                 const QString& userAgent,
                                 int timeoutMs);

    QString currentVersion_;
    int timeoutMs_ = 10000;
    bool inFlight_ = false;
    uint64_t nextRequestId_ = 0;
    uint64_t cancelledThroughId_ = 0;
    std::shared_ptr<ActiveRequest> activeReq_;
    TransportFn customTransport_;
};

} // namespace xdc

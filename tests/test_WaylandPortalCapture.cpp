/*
 * Portal start generation: no compositor/portal needed. Completed D-Bus
 * method calls simulate a late reply from a cancelled start attempt.
 */
#include "PipeWireColorFixture.h"
#include "PipeWireLeaseFixture.h"
#include "PortalRestoreTokens.h"
#include "capture/PipeWireVideoFormat.h"
#include "capture/WaylandPortalCapture.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusContext>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QElapsedTimer>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryFile>
#include <QTest>
#include <QThread>

#include <gtest/gtest.h>
#include <libdrm/drm_fourcc.h>

#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <thread>
#include <tuple>

// Runs in a child process under dbus-run-session. Tests explicitly send
// each Response, so ordering is controlled rather than based on sleeps.
static int fakeSessionCloseCount = 0;
class FakePortalSession : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.Session")
public:
    std::function<void(const QString &)> closed;
public slots:
    void Close() {
        ++fakeSessionCloseCount;
        if (closed)
            closed(message().path());
    }
};

class FakeScreenCast : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.ScreenCast")
public:
    void sessionClosed(const QString &session) {
        m_tokens.close(session);
    }
public slots:
    QDBusObjectPath CreateSession(const QVariantMap &options) {
        return request("CreateSession", options);
    }
    QDBusObjectPath SelectSources(const QDBusObjectPath &session, const QVariantMap &options) {
        m_lastSelectOptions = options;
        const auto epoch =
            m_tokens.select(session.path(), options.value("restore_token").toString(),
                            options.value("persist_mode").toUInt());
        const auto path = request("SelectSources", options);
        m_tokenRequests[path.path()] = {session.path(), epoch, false};
        return path;
    }
    QVariantMap LastSelectOptions() {
        return m_lastSelectOptions;
    }
    QDBusObjectPath Start(const QDBusObjectPath &session, const QString &,
                          const QVariantMap &options) {
        const auto path = request("Start", options);
        m_tokenRequests[path.path()] = {session.path(), m_tokens.epoch(session.path()), true};
        return path;
    }
    void EnableTokenStore(const QStringList &tokens) {
        m_tokens = {};
        m_tokens.enable();
        for (const auto &token : tokens)
            m_tokens.seed(token);
    }
    bool TokenAvailable(const QString &token) const {
        return m_tokens.available(token);
    }
    bool NeedsSelection(const QString &session) const {
        return m_tokens.needsSelection(session);
    }
    void Configure(const QString &mode) {
        m_mode = mode;
    }
    void ReleaseHeld() {
        if (m_held.type() == QDBusMessage::MethodCallMessage) {
            connection().send(
                m_held.createReply(QVariantList{QVariant::fromValue(QDBusObjectPath(m_heldPath))}));
            m_held = QDBusMessage();
        }
    }
    bool HasHeld() {
        return m_held.type() == QDBusMessage::MethodCallMessage;
    }
    int SessionCloseCount() {
        return fakeSessionCloseCount;
    }
    int RequestCount(const QString &stage) {
        return m_requests.value(stage);
    }
    void Respond(const QString &path, uint response, const QVariantMap &results) {
        const auto request = m_tokenRequests.value(path);
        if (request.start || response)
            m_tokens.finish(request.session, request.epoch, response,
                            request.start ? results.value("restore_token").toString() : QString());
        auto msg = QDBusMessage::createSignal(path, "org.freedesktop.portal.Request", "Response");
        msg.setArguments({response, results});
        QDBusConnection::sessionBus().send(msg);
    }
    void CloseSession(const QString &path) {
        sessionClosed(path);
        auto msg = QDBusMessage::createSignal(path, "org.freedesktop.portal.Session", "Closed");
        msg.setArguments({QVariantMap{}});
        QDBusConnection::sessionBus().send(msg);
    }

private:
    struct TokenRequest {
        QString session;
        quint64 epoch = 0;
        bool start = false;
    };
    PortalRestoreTokens m_tokens;
    QHash<QString, TokenRequest> m_tokenRequests;
    QDBusObjectPath request(const QString &stage, const QVariantMap &options) {
        ++m_requests[stage];
        QString sender = message().service();
        sender.remove(':');
        sender.replace('.', '_');
        const QString path = "/org/freedesktop/portal/desktop/request/" + sender + '/' +
                             options.value("handle_token").toString();
        if (m_mode == stage + "Hold" || m_mode == stage + "EarlyHold") {
            setDelayedReply(true);
            m_held = message();
            m_heldPath = path;
            if (m_mode.endsWith("EarlyHold")) {
                QVariantMap results;
                if (stage == "CreateSession")
                    results["session_handle"] = "/test/session";
                Respond(path, 0u, results);
            }
            return QDBusObjectPath("/");
        }
        if (m_mode == stage + "Error") {
            sendErrorReply(QDBusError::Failed, "injected method failure");
            return QDBusObjectPath("/");
        }
        if (m_mode == stage + "Empty") {
            setDelayedReply(true);
            connection().send(message().createReply());
            return QDBusObjectPath("/");
        }
        if (m_mode == stage + "WrongType") {
            setDelayedReply(true);
            connection().send(
                message().createReply(QVariantList{QStringLiteral("not an object path")}));
            return QDBusObjectPath("/");
        }
        return QDBusObjectPath(path);
    }
    QString m_mode;
    QVariantMap m_lastSelectOptions;
    QMap<QString, int> m_requests;
    QDBusMessage m_held;
    QString m_heldPath;
};

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    if (app.arguments().contains("--fake-portal")) {
        if (qgetenv("TROPHY_PRIVATE_PORTAL_TESTS") != "1")
            return 2;
        FakeScreenCast portal;
        FakePortalSession session;
        session.closed = [&portal](const QString &path) { portal.sessionClosed(path); };
        auto bus = QDBusConnection::sessionBus();
        if (!bus.registerService("org.freedesktop.portal.Desktop") ||
            !bus.registerObject("/org/freedesktop/portal/desktop", &portal,
                                QDBusConnection::ExportAllSlots) ||
            !bus.registerObject("/test/session", &session, QDBusConnection::ExportAllSlots) ||
            !bus.registerObject("/test/retry", &session, QDBusConnection::ExportAllSlots))
            return 2;
        return app.exec();
    }
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}

TEST(PortalRestoreTokensTest, ConsumptionAndRenewalAreSeparateAndAttemptScoped) {
    PortalRestoreTokens tokens;
    tokens.enable();
    tokens.seed("saved");
    tokens.seed("other-game");
    const auto first = tokens.select("first", "saved", 2);
    EXPECT_FALSE(tokens.available("saved")); // Consumed before any Start.
    EXPECT_FALSE(tokens.needsSelection("first"));
    tokens.close("first"); // Aborted before Start: no permission to re-save.
    EXPECT_FALSE(tokens.finish("first", first, 0, "late"));
    EXPECT_FALSE(tokens.available("late"));
    const auto retry = tokens.select("retry", "saved", 2);
    EXPECT_TRUE(tokens.needsSelection("retry")); // Same text is not a capability.
    EXPECT_TRUE(tokens.finish("retry", retry, 0, "fresh-selection"));
    EXPECT_TRUE(tokens.available("fresh-selection"));
    EXPECT_FALSE(tokens.available("saved"));
    EXPECT_TRUE(tokens.available("other-game"));
}

TEST(PortalRestoreTokensTest, SuccessfulRestoreCanReuseOrReplaceTheIdentifier) {
    for (const auto &returned : {QString("saved"), QString("rotated")}) {
        PortalRestoreTokens tokens;
        tokens.enable();
        tokens.seed("saved");
        const auto epoch = tokens.select("session", "saved", 2);
        EXPECT_FALSE(tokens.available("saved"));
        EXPECT_TRUE(tokens.finish("session", epoch, 0, returned));
        tokens.close("session");
        EXPECT_TRUE(tokens.available(returned));
        EXPECT_EQ(tokens.available("saved"), returned == "saved");
    }
}

TEST(PortalRestoreTokensTest, FailureNoPersistenceAndSupersededResponsesCannotRenew) {
    for (const uint response : {1u, 2u}) {
        PortalRestoreTokens tokens;
        tokens.enable();
        tokens.seed("saved");
        const auto epoch = tokens.select("session", "saved", 2);
        EXPECT_FALSE(tokens.finish("session", epoch, response, "ignored"));
        EXPECT_FALSE(tokens.finish("session", epoch, 0, "late"));
        EXPECT_FALSE(tokens.available("saved"));
        EXPECT_FALSE(tokens.available("ignored"));
        EXPECT_FALSE(tokens.available("late"));
    }
    PortalRestoreTokens tokens;
    tokens.enable();
    tokens.seed("saved");
    const auto old = tokens.select("session", "saved", 2);
    const auto current = tokens.select("session", {}, 0);
    EXPECT_FALSE(tokens.finish("session", old, 0, "superseded"));
    EXPECT_FALSE(tokens.finish("session", current, 0, "ephemeral"));
    EXPECT_FALSE(tokens.available("superseded"));
    EXPECT_FALSE(tokens.available("ephemeral"));
}

namespace TrophyBackend {
class WaylandPortalCaptureTest : public ::testing::Test {
protected:
    QProcess fake;
    bool startFake() {
        // Never replace or talk to a real session portal, even if launched
        // directly rather than through the CTest private-bus launcher.
        if (qgetenv("TROPHY_PRIVATE_PORTAL_TESTS") != "1")
            return false;
        const QString address = QString::fromUtf8(qgetenv("DBUS_SESSION_BUS_ADDRESS"));
        if (address.contains("/run/user/") || address.isEmpty())
            return false;
        if (QDBusConnection::sessionBus().interface()->isServiceRegistered(
                "org.freedesktop.portal.Desktop"))
            return false;
        fake.start(QCoreApplication::applicationFilePath(), {"--fake-portal"});
        if (!fake.waitForStarted(3000))
            return false;
        return waitUntil([] {
            return QDBusConnection::sessionBus()
                .interface()
                ->isServiceRegistered("org.freedesktop.portal.Desktop")
                .value();
        });
    }
    void TearDown() override {
        if (fake.state() != QProcess::NotRunning) {
            fake.terminate();
            if (!fake.waitForFinished(3000)) {
                fake.kill();
                fake.waitForFinished(3000);
            }
        }
    }
    template <class Predicate>
    static bool waitUntil(Predicate predicate) {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 3000) {
            QCoreApplication::processEvents();
            if (predicate())
                return true;
            QThread::msleep(1);
        }
        return false;
    }
    static QDBusMessage control(const QString &method, const QVariantList &args) {
        auto msg = QDBusMessage::createMethodCall("org.freedesktop.portal.Desktop",
                                                  "/org/freedesktop/portal/desktop",
                                                  "org.freedesktop.portal.ScreenCast", method);
        msg.setArguments(args);
        return QDBusConnection::sessionBus().call(msg, QDBus::Block, 3000);
    }
    static void timeout(WaylandPortalCapture &capture) {
        capture.onStartWatchdogTimeout();
    }
    static bool starting(const WaylandPortalCapture &capture) {
        return capture.m_starting;
    }
    static void restore(WaylandPortalCapture &capture) {
        capture.m_restoreToken = "saved-token";
        capture.m_restoreTokenUsed = true;
    }
    static void arm(WaylandPortalCapture &capture, quint64 generation, const QString &requestPath) {
        capture.m_starting = true;
        capture.m_startGeneration = generation;
        capture.m_attemptGeneration = generation;
        capture.m_pendingRequestPath = requestPath;
        capture.m_pendingStage = WaylandPortalCapture::PendingStage::Create;
    }

    static void deliverOldCreateReply(WaylandPortalCapture &capture, quint64 generation) {
        QDBusMessage message = QDBusMessage::createMethodCall(
            "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
            "org.freedesktop.portal.ScreenCast", "CreateSession");
        auto *watcher = new QDBusPendingCallWatcher(
            QDBusPendingCall::fromCompletedCall(
                message.createReply(QVariantList{QVariant::fromValue(
                    QDBusObjectPath("/org/freedesktop/portal/desktop/request/old"))})),
            &capture);
        capture.onCreateSessionCallFinished(watcher, generation);
    }

    static QString pendingPath(const WaylandPortalCapture &capture) {
        return capture.m_pendingRequestPath;
    }
    static bool captureStageIsSelect(const WaylandPortalCapture &capture) {
        return capture.m_pendingStage == WaylandPortalCapture::PendingStage::Select;
    }
    static bool captureStageIsStart(const WaylandPortalCapture &capture) {
        return capture.m_pendingStage == WaylandPortalCapture::PendingStage::Start;
    }
    bool beginTokenRestore(WaylandPortalCapture &capture, const QString &token,
                           const QString &session) {
        const int previous =
            control("RequestCount", {"SelectSources"}).arguments().value(0).toInt();
        CaptureConfig config;
        config.useDmaBuf = false;
        config.waylandRestoreToken = token;
        if (!capture.initialize(config) || !capture.startCapture())
            return false;
        if (!waitUntil([&] { return !pendingPath(capture).isEmpty(); }))
            return false;
        const auto create = pendingPath(capture);
        control("Respond", {create, 0u, QVariantMap{{"session_handle", session}}});
        return waitUntil([&] {
            return captureStageIsSelect(capture) &&
                   control("RequestCount", {"SelectSources"}).arguments().value(0).toInt() ==
                       previous + 1;
        });
    }
    bool advanceToStart(WaylandPortalCapture &capture) {
        const auto select = pendingPath(capture);
        control("Respond", {select, 0u, QVariantMap{}});
        return waitUntil(
            [&] { return captureStageIsStart(capture) && pendingPath(capture) != select; });
    }

    static bool responseSubscribed(const WaylandPortalCapture &capture) {
        return capture.m_responseSubscribed;
    }

    static void cancel(WaylandPortalCapture &capture) {
        capture.m_startWatchdog.start(5000);
        capture.clearStartGuard();
    }
    static quint64 generation(const WaylandPortalCapture &capture) {
        return capture.m_startGeneration;
    }
    static bool watchdogActive(const WaylandPortalCapture &capture) {
        return capture.m_startWatchdog.isActive();
    }
    static void deliverMetadata(WaylandPortalCapture &capture, quint64 request = 0) {
        capture.applySourceMetadata("Old Game", 1234, true, request);
    }
    static void setPortalAppId(WaylandPortalCapture &capture, const QString &appId) {
        capture.m_sourceAppId = appId;
    }
    static void simulateCapturing(WaylandPortalCapture &capture, quint64 request) {
        capture.m_startGeneration = request;
        capture.m_capturing = true;
    }
    static void nativeStop(WaylandPortalCapture &capture, std::function<void()> hook) {
        capture.m_nativeStopOverride = std::move(hook);
    }
    static bool retiring(const WaylandPortalCapture &capture) {
        return capture.m_retiring.load();
    }
    static void enableNative(WaylandPortalCapture &capture, quint64 generation) {
        capture.m_nativeGeneration.store(generation);
        capture.m_nativeEventsEnabled.store(true);
    }
    static void bufferSource(WaylandPortalCapture &capture,
                             const std::shared_ptr<PipeWireBufferLease> &leases, int width = 64,
                             int height = 32) {
        enableNative(capture, 7);
        capture.m_bufferLeases = leases;
        capture.m_resolutionWidth = width;
        capture.m_resolutionHeight = height;
        capture.m_negotiatedFormat = DRM_FORMAT_XRGB8888;
        capture.m_negotiatedModifier = 0x0200000000000001ULL; // Fixture, not GPU evidence.
    }
    static bool deliverBuffer(WaylandPortalCapture &capture, pw_buffer &buffer) {
        return capture.processBuffer(&buffer);
    }
    static void stopBuffers(WaylandPortalCapture &capture) {
        capture.m_nativeEventsEnabled = false;
        capture.stopPipeWireStream();
    }
    static void postNative(WaylandPortalCapture &capture, quint64 generation) {
        capture.postNativeReady(generation);
        capture.postNativeError("old native error", generation);
    }
    static void nativeError(WaylandPortalCapture &capture) {
        WaylandPortalCapture::on_stream_state_changed(
            &capture, PW_STREAM_STATE_STREAMING, PW_STREAM_STATE_ERROR, "retired native error");
    }
    static void format(WaylandPortalCapture &capture, const spa_pod *value) {
        WaylandPortalCapture::on_stream_param_changed(&capture, SPA_PARAM_Format, value);
    }
    static void queueReady(WaylandPortalCapture &capture, quint64 generation) {
        capture.postNativeReady(generation);
    }
    static void coreError(WaylandPortalCapture &capture, uint32_t id, int error) {
        WaylandPortalCapture::on_core_error(&capture, id, 0, error, "injected disconnect");
    }
    static void node(WaylandPortalCapture &capture, uint32_t id) {
        capture.m_pipewireNodeId = id;
    }
    static void removeNode(WaylandPortalCapture &capture, uint32_t id) {
        WaylandPortalCapture::on_registry_global_remove(&capture, id);
    }
    void nodeClosureRace(int scenario) {
        WaylandPortalCapture capture;
        simulateCapturing(capture, 7);
        enableNative(capture, 7);
        node(capture, 101);
        std::promise<void> release;
        const auto future = release.get_future().share();
        auto completed = std::make_shared<std::atomic_bool>(false);
        auto calls = std::make_shared<std::atomic_int>(0);
        capture.m_nodeDestructionLookup = [future, completed, calls, scenario](uint32_t, uint32_t,
                                                                               uint64_t) {
            ++*calls;
            future.wait();
            completed->store(true);
            return scenario != 1;
        };
        QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
        if (scenario != 3) {
            removeNode(capture, 101);
            removeNode(capture, 101); // Duplicate callbacks cannot stack probes.
        }
        capture.portalSessionLost("sharing closed",
                                  IVideoCaptureSource::CaptureErrorKind::SessionClosed);
        EXPECT_FALSE(capture.isCapturing()); // Delivery retires before attestation.
        if (scenario == 3) {
            EXPECT_EQ(errors.size(), 1);
            removeNode(capture, 101); // Closed alone cannot authorize a later probe.
            QCoreApplication::processEvents();
            EXPECT_EQ(calls->load(), 0);
            EXPECT_EQ(capture.lastErrorKind(),
                      IVideoCaptureSource::CaptureErrorKind::SessionClosed);
            return;
        }
        EXPECT_EQ(errors.size(), 0);
        EXPECT_FALSE(capture.startCapture());
        QCoreApplication::processEvents(); // Dispatch the pre-Closed node removal.
        if (scenario == 2) {
            capture.stopCapture();
            simulateCapturing(capture, 9);
            enableNative(capture, 9);
        }
        release.set_value();
        ASSERT_TRUE(waitUntil([&] { return completed->load(); }));
        if (scenario == 2) {
            QTest::qWait(20);
            EXPECT_EQ(errors.size(), 0); // Neither Stop nor a new attempt inherits it.
        } else {
            ASSERT_TRUE(waitUntil([&] { return errors.size() == 1; }));
            EXPECT_EQ(capture.lastErrorKind(),
                      scenario == 1 ? IVideoCaptureSource::CaptureErrorKind::SessionClosed
                                    : IVideoCaptureSource::CaptureErrorKind::SourceDestroyed);
            postNative(capture, 7);
            QCoreApplication::processEvents();
            EXPECT_EQ(errors.size(), 1);
        }
        EXPECT_EQ(calls->load(), 1);
    }
    static void activatePortalOnly(WaylandPortalCapture &capture) {
        // Exercise real D-Bus session lifecycle without claiming native video
        // negotiation: only the final PipeWire-start boundary is emulated here.
        capture.clearStartGuard();
        capture.m_capturing = true;
        enableNative(capture, capture.m_startGeneration);
    }
    void createPortalSession(WaylandPortalCapture &capture,
                             const QString &session = QStringLiteral("/test/session")) {
        CaptureConfig config;
        config.useDmaBuf = false;
        ASSERT_TRUE(capture.initialize(config));
        ASSERT_TRUE(capture.startCapture());
        ASSERT_TRUE(waitUntil([&] { return !pendingPath(capture).isEmpty(); }));
        ASSERT_EQ(
            control("Respond", {pendingPath(capture), 0u, QVariantMap{{"session_handle", session}}})
                .type(),
            QDBusMessage::ReplyMessage);
        ASSERT_TRUE(waitUntil([&] { return captureStageIsSelect(capture); }));
    }
};
} // namespace TrophyBackend

class PortalTestEnvironment : public ::testing::Environment {
    void SetUp() override {
        if (!QCoreApplication::instance()) {
            static int argc = 1;
            static char arg0[] = "test";
            static char *argv[] = {arg0, nullptr};
            new QCoreApplication(argc, argv);
        }
    }
};
static const auto *portalTestEnvironment =
    testing::AddGlobalTestEnvironment(new PortalTestEnvironment);

using namespace TrophyBackend;

TEST_F(WaylandPortalCaptureTest, DiagnosticGrantIsEphemeralWithoutChangingRecordingDefault) {
    if (!startFake())
        GTEST_SKIP() << "Requires the private portal launcher";
    for (bool persistent : {false, true}) {
        WaylandPortalCapture capture;
        CaptureConfig config;
        config.useDmaBuf = false;
        config.persistPermission = persistent;
        config.captureMouseCursor = !persistent; // Exercise both portal cursor modes too.
        ASSERT_TRUE(capture.initialize(config));
        ASSERT_TRUE(capture.startCapture());
        ASSERT_TRUE(waitUntil([&] { return !pendingPath(capture).isEmpty(); }));
        ASSERT_EQ(
            control("Respond", {pendingPath(capture), 0u,
                                QVariantMap{{"session_handle", QStringLiteral("/test/session")}}})
                .type(),
            QDBusMessage::ReplyMessage);
        ASSERT_TRUE(waitUntil([&] { return captureStageIsSelect(capture); }));
        QVariantMap options;
        ASSERT_TRUE(waitUntil([&] {
            const auto reply = control("LastSelectOptions", {});
            if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty())
                return false;
            options = qdbus_cast<QVariantMap>(reply.arguments().front());
            return !options.value("handle_token").toString().isEmpty() &&
                   pendingPath(capture).endsWith(options.value("handle_token").toString());
        }));
        EXPECT_EQ(options.value("persist_mode").toUInt(), persistent ? 2u : 0u);
        EXPECT_EQ(options.value("cursor_mode").toUInt(), persistent ? 1u : 2u);
        EXPECT_FALSE(options.contains("restore_token"));
        capture.stopCapture();
    }
}

namespace {
struct CaptureBuffer {
    QTemporaryFile allocation;
    spa_chunk chunks[4]{};
    spa_data data[4]{};
    spa_buffer buffer{};
    pw_buffer native{};
    explicit CaptureBuffer(uint32_t planes = 2) {
        if (!allocation.open() || !allocation.resize(65536))
            return;
        for (uint32_t i = 0; i < 4; ++i) {
            chunks[i].stride = i ? 64 : 256;
            chunks[i].offset = i ? 32768 + (i - 1) * 4096 : 0;
            data[i].type = SPA_DATA_DmaBuf;
            data[i].fd = allocation.handle();
            data[i].chunk = &chunks[i];
        }
        buffer.datas = data;
        buffer.n_datas = planes;
        native.buffer = &buffer;
    }
};
} // namespace

TEST_F(WaylandPortalCaptureTest, MultiPlaneCallbacksSurviveRemovalResizeAndShmTransition) {
    PipeWireLeaseFixture native;
    ASSERT_TRUE(native.leases);
    WaylandPortalCapture capture;
    bufferSource(capture, native.leases);
    std::vector<QueuedFrame> received;
    capture.setFrameCallback([&](const VideoFrame &frame) { received.emplace_back(frame); });
    CaptureBuffer first;
    ASSERT_TRUE(first.allocation.isOpen());
    ASSERT_TRUE(deliverBuffer(capture, first.native));
    ASSERT_EQ(received.size(), 1u);
    const int firstAux = received[0].dmaBufLayout().planes[1].fd;
    EXPECT_EQ(received[0].data, nullptr);
    native.drain();
    EXPECT_TRUE(native.returned.empty());

    native.leases->removed(&first.native);
    first.allocation.close();
    EXPECT_GE(fcntl(firstAux, F_GETFD), 0); // Queued snapshot owns all plane handles.
    // Simulate the format boundary; real IPC/SHM format changes are covered by
    // RecordingFailureTest. These callbacks exercise the multi-plane data path.
    bufferSource(capture, native.leases, 128, 64);
    CaptureBuffer resized(4);
    resized.chunks[0].stride = 512;
    ASSERT_TRUE(deliverBuffer(capture, resized.native));
    ASSERT_EQ(received.size(), 2u);
    EXPECT_EQ(received[1].width, 128);
    EXPECT_EQ(received[1].height, 64);
    EXPECT_EQ(received[1].dmaBufLayout().count, 4u);
    received[1].requestCpuFallback();
    received[1].requestCpuFallback();
    native.drain();
    EXPECT_EQ(native.fallbacks, 1);

    std::vector<uint8_t> pixels(128 * 64 * 4, 71);
    spa_chunk chunk{0, uint32_t(pixels.size()), 512, 0};
    spa_data data{};
    data.type = SPA_DATA_MemPtr;
    data.data = pixels.data();
    data.maxsize = pixels.size();
    data.chunk = &chunk;
    spa_buffer shm{};
    shm.n_datas = 1;
    shm.datas = &data;
    pw_buffer shared{};
    shared.buffer = &shm;
    EXPECT_FALSE(deliverBuffer(capture, shared)); // Wrapper immediately returns SHM.
    ASSERT_EQ(received.size(), 3u);
    EXPECT_FALSE(received[2].isDmaBuf);
    EXPECT_FALSE(received[2].bufferLease);
    pixels[0] = 99;
    EXPECT_EQ(received[2].data[0], 71); // Borrowed SHM was copied before return.
    received.clear();
    native.drain();
    ASSERT_EQ(native.returned.size(), 1u);
    EXPECT_EQ(native.returned[0], &resized.native); // Removed first buffer is never queued.
    EXPECT_LT(fcntl(firstAux, F_GETFD), 0);
}

TEST_F(WaylandPortalCaptureTest, StopWithQueuedMultiPlaneFramesDisarmsLateReturnsAndFallback) {
    PipeWireLeaseFixture native;
    ASSERT_TRUE(native.leases);
    WaylandPortalCapture capture;
    bufferSource(capture, native.leases);
    std::unique_ptr<QueuedFrame> queued;
    int callbacks = 0;
    capture.setFrameCallback([&](const VideoFrame &frame) {
        ++callbacks;
        queued = std::make_unique<QueuedFrame>(frame);
    });
    CaptureBuffer buffer;
    ASSERT_TRUE(deliverBuffer(capture, buffer.native));
    ASSERT_TRUE(queued);
    const int auxiliary = queued->dmaBufLayout().planes[1].fd;
    stopBuffers(capture);
    buffer.allocation.close();
    EXPECT_GE(fcntl(auxiliary, F_GETFD), 0);
    queued->requestCpuFallback();
    std::thread worker([frame = std::move(queued)]() mutable { frame.reset(); });
    worker.join();
    native.drain();
    EXPECT_TRUE(native.returned.empty());
    EXPECT_EQ(native.fallbacks, 0);
    EXPECT_LT(fcntl(auxiliary, F_GETFD), 0);
    EXPECT_FALSE(deliverBuffer(capture, buffer.native));
    EXPECT_EQ(callbacks, 1);
}

TEST_F(WaylandPortalCaptureTest, MalformedAuxiliaryPlanesRequestFallbackOnceWithoutDelivery) {
    PipeWireLeaseFixture native;
    ASSERT_TRUE(native.leases);
    WaylandPortalCapture capture;
    bufferSource(capture, native.leases);
    int callbacks = 0;
    capture.setFrameCallback([&](const VideoFrame &) { ++callbacks; });
    for (int kind = 0; kind < 5; ++kind) {
        SCOPED_TRACE(kind);
        CaptureBuffer bad;
        switch (kind) {
        case 0:
            bad.buffer.n_datas = 5;
            break;
        case 1:
            bad.data[1].type = 5;
            break; // SyncObj protocol tag; also reject on older SPA headers.
        case 2:
            bad.data[1].fd = -1;
            break;
        case 3:
            bad.data[1].mapoffset = 4096;
            break;
        case 4:
            bad.chunks[1].flags = SPA_CHUNK_FLAG_CORRUPTED;
            break;
        }
        EXPECT_FALSE(deliverBuffer(capture, bad.native));
    }
    native.drain();
    EXPECT_EQ(callbacks, 0);
    EXPECT_EQ(native.fallbacks, 1);
    EXPECT_TRUE(native.returned.empty()); // No retained leases for rejected buffers.
    CaptureBuffer single(1);
    EXPECT_TRUE(deliverBuffer(capture, single.native));
    EXPECT_EQ(callbacks, 1);
    native.drain();
    ASSERT_EQ(native.returned.size(), 1u);
    EXPECT_EQ(native.returned[0], &single.native);
}

TEST_F(WaylandPortalCaptureTest, ClearingCallbackWaitsForInFlightMultiPlaneDelivery) {
    PipeWireLeaseFixture native;
    ASSERT_TRUE(native.leases);
    WaylandPortalCapture capture;
    bufferSource(capture, native.leases);
    CaptureBuffer buffer;
    std::promise<void> entered, finish, clearing;
    auto enteredFuture = entered.get_future();
    auto finishFuture = finish.get_future().share();
    auto clearingFuture = clearing.get_future();
    std::atomic<int> calls{0};
    capture.setFrameCallback([&](const VideoFrame &frame) {
        EXPECT_EQ(frame.dmaBufLayout().count, 2u);
        if (++calls == 1)
            entered.set_value();
        EXPECT_EQ(finishFuture.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    });
    auto delivery =
        std::async(std::launch::async, [&] { return deliverBuffer(capture, buffer.native); });
    ASSERT_EQ(enteredFuture.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    auto clear = std::async(std::launch::async, [&] {
        clearing.set_value();
        capture.setFrameCallback({});
    });
    ASSERT_EQ(clearingFuture.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    EXPECT_EQ(clear.wait_for(std::chrono::milliseconds(20)), std::future_status::timeout);
    finish.set_value();
    ASSERT_EQ(delivery.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    EXPECT_TRUE(delivery.get());
    clear.get();
    native.drain();
    ASSERT_EQ(native.returned.size(), 1u);
    EXPECT_TRUE(deliverBuffer(capture, buffer.native));
    native.drain();
    EXPECT_EQ(calls.load(), 1);
    EXPECT_EQ(native.returned.size(), 2u);
}

TEST_F(WaylandPortalCaptureTest, ExplicitCancellationIsDistinctFromPortalFailureAtEveryStage) {
    if (!startFake())
        GTEST_SKIP() << "Requires private portal launcher";
    for (int stage = 0; stage < 3; ++stage) {
        for (uint response : {1u, 2u}) {
            SCOPED_TRACE(stage);
            SCOPED_TRACE(response);
            WaylandPortalCapture capture;
            CaptureConfig config;
            config.useDmaBuf = false;
            ASSERT_TRUE(capture.initialize(config));
            QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
            ASSERT_TRUE(capture.startCapture());
            ASSERT_TRUE(waitUntil([&] { return !pendingPath(capture).isEmpty(); }));
            if (stage > 0) {
                ASSERT_EQ(control("Respond", {pendingPath(capture), 0u,
                                              QVariantMap{{"session_handle", "/test/session"}}})
                              .type(),
                          QDBusMessage::ReplyMessage);
                ASSERT_TRUE(waitUntil([&] { return captureStageIsSelect(capture); }));
            }
            if (stage > 1) {
                ASSERT_EQ(control("Respond", {pendingPath(capture), 0u, QVariantMap{}}).type(),
                          QDBusMessage::ReplyMessage);
                ASSERT_TRUE(waitUntil([&] { return captureStageIsStart(capture); }));
            }
            ASSERT_EQ(control("Respond", {pendingPath(capture), response, QVariantMap{}}).type(),
                      QDBusMessage::ReplyMessage);
            ASSERT_TRUE(waitUntil([&] { return errors.size() == 1; }));
            EXPECT_EQ(capture.lastErrorKind(),
                      response == 1u ? IVideoCaptureSource::CaptureErrorKind::Cancelled
                                     : IVideoCaptureSource::CaptureErrorKind::Other);
            EXPECT_FALSE(starting(capture));
        }
    }
}

TEST_F(WaylandPortalCaptureTest, GrantedNodeRemovalIgnoresOtherNodesAndRetiredGenerations) {
    WaylandPortalCapture capture;
    simulateCapturing(capture, 7);
    enableNative(capture, 7);
    node(capture, 101);
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    QSignalSpy ready(&capture, &IVideoCaptureSource::ready);
    removeNode(capture, 202);
    QCoreApplication::processEvents();
    EXPECT_EQ(errors.size(), 0);
    EXPECT_TRUE(capture.isCapturing());
    removeNode(capture, 101);
    removeNode(capture, 101);
    ASSERT_TRUE(waitUntil([&] { return errors.size() == 1; }));
    EXPECT_EQ(capture.lastErrorKind(), IVideoCaptureSource::CaptureErrorKind::SourceUnavailable);
    EXPECT_FALSE(capture.isCapturing());
    EXPECT_FALSE(capture.startCapture());
    capture.stopCapture();
    simulateCapturing(capture, 12);
    enableNative(capture, 12);
    node(capture, 303);
    removeNode(capture, 101);
    postNative(capture, 7);
    QCoreApplication::processEvents();
    EXPECT_TRUE(capture.isCapturing());
    EXPECT_EQ(errors.size(), 1);
    EXPECT_EQ(ready.size(), 0);
    capture.stopCapture();
    removeNode(capture, 303);
    QCoreApplication::processEvents();
    EXPECT_EQ(errors.size(), 1);
}

TEST_F(WaylandPortalCaptureTest, HighBitNodeIdStillTriggersRemovalHandling) {
    WaylandPortalCapture capture;
    simulateCapturing(capture, 7);
    enableNative(capture, 7);
    constexpr uint32_t highBitId = 0x80000000u;
    node(capture, highBitId);
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    removeNode(capture, highBitId);
    ASSERT_TRUE(waitUntil([&] { return errors.size() == 1; }));
    EXPECT_EQ(capture.lastErrorKind(), IVideoCaptureSource::CaptureErrorKind::SourceUnavailable);
    EXPECT_FALSE(capture.isCapturing());
    capture.stopCapture();
}

TEST_F(WaylandPortalCaptureTest, PortalClosedCannotErasePendingProvenNodeDestruction) {
    nodeClosureRace(0);
}

TEST_F(WaylandPortalCaptureTest, InconclusivePendingNodeCheckKeepsPortalClosureTerminal) {
    nodeClosureRace(1);
}

TEST_F(WaylandPortalCaptureTest, StopAndNewAttemptDiscardPendingClosedNodeCheck) {
    nodeClosureRace(2);
}

TEST_F(WaylandPortalCaptureTest, PortalClosureAloneNeverStartsDestructionAttestation) {
    nodeClosureRace(3);
}

TEST_F(WaylandPortalCaptureTest, ExplicitHdrFormatFailsWithoutPublishingSdrReady) {
    for (auto transfer : {TrophyTest::spaTransferPq, TrophyTest::spaTransferHlg}) {
        WaylandPortalCapture capture;
        simulateCapturing(capture, 7);
        enableNative(capture, 7);
        QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
        QSignalSpy ready(&capture, &IVideoCaptureSource::ready);
        uint8_t storage[512];
        auto builder = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
        spa_video_info_raw info{};
        info.format = SPA_VIDEO_FORMAT_BGRx;
        info.size = SPA_RECTANGLE(320, 180);
        info.transfer_function = transfer;
        const auto *value = spa_format_video_raw_build(&builder, SPA_PARAM_Format, &info);
        // A valid earlier format may already have queued ready(). Rejection must
        // fence it immediately, not only once its own queued error is processed.
        queueReady(capture, 7);
        format(capture, value);
        ASSERT_TRUE(waitUntil([&] { return errors.size() == 1; }));
        EXPECT_TRUE(errors[0][0].toString().contains("colour characteristics"));
        EXPECT_EQ(ready.size(), 0);
        EXPECT_FALSE(capture.isCapturing());
        EXPECT_TRUE(retiring(capture));
        capture.stopCapture();
        CaptureConfig config;
        config.useDmaBuf = false;
        ASSERT_TRUE(capture.initialize(config));
        simulateCapturing(capture, 12);
        enableNative(capture, 12);
        queueReady(capture, 12);
        ASSERT_TRUE(waitUntil([&] { return ready.size() == 1; }));
        EXPECT_EQ(errors.size(), 1);
        capture.stopCapture();
    }
}

TEST_F(WaylandPortalCaptureTest, NativeCoreAndStreamLossRetireOnceButObjectErrorsDoNot) {
    WaylandPortalCapture capture;
    simulateCapturing(capture, 7);
    enableNative(capture, 7);
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    QSignalSpy ready(&capture, &IVideoCaptureSource::ready);
    coreError(capture, 42, -EINVAL);
    QCoreApplication::processEvents();
    EXPECT_TRUE(capture.isCapturing());
    EXPECT_EQ(errors.size(), 0);
    coreError(capture, PW_ID_CORE, -EPIPE);
    nativeError(capture);
    postNative(capture, 7);
    ASSERT_TRUE(waitUntil([&] { return errors.size() == 1; }));
    EXPECT_EQ(capture.lastErrorKind(), IVideoCaptureSource::CaptureErrorKind::Other);
    QCoreApplication::processEvents();
    EXPECT_FALSE(capture.isCapturing());
    EXPECT_TRUE(retiring(capture));
    EXPECT_EQ(errors.size(), 1);
    EXPECT_EQ(ready.size(), 0);
    EXPECT_FALSE(capture.startCapture());
    capture.stopCapture();
    CaptureConfig config;
    config.useDmaBuf = false;
    EXPECT_TRUE(capture.initialize(config));
}

TEST_F(WaylandPortalCaptureTest, PortalClosedDuringSelectionRejectsLateResponseAndAllowsRetry) {
    if (!startFake())
        GTEST_SKIP() << "Requires private fake portal";
    WaylandPortalCapture capture;
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    createPortalSession(capture);
    const QString oldRequest = pendingPath(capture);
    control("CloseSession", {"/test/session"});
    ASSERT_TRUE(waitUntil([&] { return errors.size() == 1; }));
    EXPECT_EQ(capture.lastErrorKind(), IVideoCaptureSource::CaptureErrorKind::SessionClosed);
    EXPECT_FALSE(starting(capture));
    EXPECT_FALSE(watchdogActive(capture));
    EXPECT_FALSE(capture.isCapturing());
    EXPECT_FALSE(capture.startCapture()); // Native retirement must finish first.
    capture.stopCapture();
    ASSERT_TRUE(capture.startCapture());
    const auto retry = pendingPath(capture);
    control("Respond", {oldRequest, 0u, QVariantMap{}});
    QTest::qWait(20);
    EXPECT_EQ(pendingPath(capture), retry);
    EXPECT_EQ(errors.size(), 1);
    capture.stopCapture();
}

TEST_F(WaylandPortalCaptureTest, ActivePortalClosureIgnoresWrongPathSenderAndRetiredNativeEvents) {
    if (!startFake())
        GTEST_SKIP() << "Requires private fake portal";
    WaylandPortalCapture capture;
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    QSignalSpy ready(&capture, &IVideoCaptureSource::ready);
    createPortalSession(capture);
    activatePortalOnly(capture);
    const auto activeGeneration = generation(capture);
    control("CloseSession", {"/test/unrelated"});
    auto foreign =
        QDBusMessage::createSignal("/test/session", "org.freedesktop.portal.Session", "Closed");
    foreign.setArguments({QVariantMap{}});
    QDBusConnection::sessionBus().send(foreign);
    QTest::qWait(20);
    EXPECT_TRUE(capture.isCapturing());
    EXPECT_EQ(errors.size(), 0);
    control("CloseSession", {"/test/session"});
    ASSERT_TRUE(waitUntil([&] { return errors.size() == 1; }));
    EXPECT_EQ(capture.lastErrorKind(), IVideoCaptureSource::CaptureErrorKind::SessionClosed);
    EXPECT_FALSE(capture.isCapturing());
    EXPECT_FALSE(capture.startCapture());
    control("CloseSession", {"/test/session"});
    postNative(capture, activeGeneration);
    QTest::qWait(20);
    EXPECT_EQ(errors.size(), 1);
    EXPECT_EQ(ready.size(), 0);
    capture.stopCapture();
    createPortalSession(capture, "/test/retry");
    control("CloseSession", {"/test/session"});
    QTest::qWait(20);
    EXPECT_EQ(errors.size(), 1);
    EXPECT_TRUE(starting(capture));
    capture.stopCapture();
}

TEST_F(WaylandPortalCaptureTest, ActivePortalServiceExitReportsOnceAndReplacementCanCreateSession) {
    if (!startFake())
        GTEST_SKIP() << "Requires private fake portal";
    WaylandPortalCapture capture;
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    createPortalSession(capture);
    activatePortalOnly(capture);
    fake.kill();
    ASSERT_TRUE(fake.waitForFinished(3000));
    ASSERT_TRUE(waitUntil([&] { return errors.size() == 1; }));
    EXPECT_FALSE(capture.isCapturing());
    EXPECT_FALSE(watchdogActive(capture));
    capture.stopCapture();
    ASSERT_TRUE(startFake());
    createPortalSession(capture);
    EXPECT_TRUE(starting(capture));
    EXPECT_EQ(errors.size(), 1);
    capture.stopCapture();
}

TEST_F(WaylandPortalCaptureTest, StoppedCaptureRejectsLateMetadata) {
    WaylandPortalCapture capture;
    capture.stopCapture();
    deliverMetadata(capture);
    EXPECT_TRUE(capture.sourceLabel().isEmpty());
    EXPECT_EQ(capture.sourcePid(), 0u);
}

TEST_F(WaylandPortalCaptureTest, PreparedStopDoesNotWaitForNativeTeardownAndBlocksRestart) {
    WaylandPortalCapture capture;
    simulateCapturing(capture, 4);
    enableNative(capture, 4);
    QSignalSpy stopped(&capture, &IVideoCaptureSource::captureStopped);
    QSignalSpy ready(&capture, &IVideoCaptureSource::ready);
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    postNative(capture, 4); // Queued before cancellation, delivered after it.
    std::mutex mutex;
    std::condition_variable condition;
    bool entered = false, release = false;
    nativeStop(capture, [&] {
        std::unique_lock lock(mutex);
        entered = true;
        condition.notify_all();
        condition.wait_for(lock, std::chrono::seconds(3), [&] { return release; });
    });
    capture.prepareStopCapture();
    EXPECT_FALSE(capture.isCapturing());
    EXPECT_TRUE(retiring(capture));
    EXPECT_EQ(stopped.count(), 1);
    EXPECT_FALSE(watchdogActive(capture));
    std::jthread worker([&] { capture.finishStopCapture(); });
    EXPECT_TRUE(waitUntil([&] {
        std::lock_guard lock(mutex);
        return entered;
    }));
    int beats = 0;
    QTimer heartbeat;
    QObject::connect(&heartbeat, &QTimer::timeout, [&] { ++beats; });
    heartbeat.start(1);
    EXPECT_TRUE(waitUntil([&] { return beats >= 20; }));
    EXPECT_TRUE(retiring(capture));
    EXPECT_FALSE(capture.startCapture());
    capture.requestScreenShare();
    EXPECT_FALSE(starting(capture));
    EXPECT_FALSE(capture.initialize(CaptureConfig{}));
    capture.prepareStopCapture(); // Idempotent; no duplicate logical-stop signal.
    nativeError(capture);
    QCoreApplication::processEvents();
    EXPECT_EQ(stopped.count(), 1);
    EXPECT_EQ(ready.count(), 0);
    EXPECT_EQ(errors.count(), 0);
    {
        std::lock_guard lock(mutex);
        release = true;
    }
    condition.notify_all();
    worker.join();
    EXPECT_FALSE(retiring(capture));
    CaptureConfig config;
    config.useDmaBuf = false; // No EGL/GPU access in this test.
    EXPECT_TRUE(capture.initialize(config));
    enableNative(capture, 8);
    postNative(capture, 4); // Old queued native generation cannot reach a reuse.
    QCoreApplication::processEvents();
    EXPECT_EQ(ready.count(), 0);
    EXPECT_EQ(errors.count(), 0);
    nativeStop(capture, {});
}

TEST_F(WaylandPortalCaptureTest, PreparedStopCancelsPortalSubscriptionsBeforeWorkerFinish) {
    if (!startFake())
        GTEST_SKIP() << "requires private dbus-run-session bus";
    WaylandPortalCapture capture;
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    capture.requestScreenShare();
    ASSERT_TRUE(waitUntil([&] { return !pendingPath(capture).isEmpty(); }));
    const QString create = pendingPath(capture);
    control("Respond", {create, 0u, QVariantMap{{"session_handle", "/test/session"}}});
    ASSERT_TRUE(waitUntil(
        [&] { return !pendingPath(capture).isEmpty() && pendingPath(capture) != create; }));
    const QString select = pendingPath(capture);
    capture.prepareStopCapture();
    EXPECT_TRUE(retiring(capture));
    EXPECT_FALSE(starting(capture));
    EXPECT_FALSE(watchdogActive(capture));
    EXPECT_TRUE(pendingPath(capture).isEmpty());
    ASSERT_TRUE(waitUntil(
        [] { return control("SessionCloseCount", {}).arguments().value(0).toInt() == 1; }));
    control("Respond", {select, 0u, QVariantMap{}});
    QCoreApplication::processEvents();
    EXPECT_EQ(errors.count(), 0);
    EXPECT_FALSE(capture.startCapture());
    std::jthread worker([&] { capture.finishStopCapture(); });
    worker.join();
    EXPECT_FALSE(retiring(capture));
}

TEST_F(WaylandPortalCaptureTest, RestartedCaptureRejectsPriorMetadataGeneration) {
    WaylandPortalCapture capture;
    simulateCapturing(capture, 4);
    deliverMetadata(capture, 2);
    EXPECT_TRUE(capture.sourceLabel().isEmpty());
    EXPECT_EQ(capture.sourcePid(), 0u);
    deliverMetadata(capture, 4);
    EXPECT_EQ(capture.sourceLabel(), "Old Game");
    EXPECT_EQ(capture.sourcePid(), 1234u);
    // No native stream was created; teardown takes its null-resource path.
    capture.stopCapture();
}

TEST_F(WaylandPortalCaptureTest, ReinitializationClearsPreviousSourceIdentity) {
    WaylandPortalCapture capture;
    simulateCapturing(capture, 4);
    setPortalAppId(capture, QStringLiteral("org.example.OldGame"));
    deliverMetadata(capture, 4);
    ASSERT_EQ(capture.sourceLabel(), "Old Game");
    ASSERT_EQ(capture.sourcePid(), 1234u);
    capture.stopCapture();

    CaptureConfig config;
    config.useDmaBuf = false;
    ASSERT_TRUE(capture.initialize(config));
    EXPECT_TRUE(capture.sourceLabel().isEmpty());
    EXPECT_EQ(capture.sourcePid(), 0u);
    EXPECT_TRUE(capture.sourceProcessName().isEmpty());
}

TEST_F(WaylandPortalCaptureTest, ResponseSubscriptionExistsBeforeAnyPortalCall) {
    // The daemon only delivers a signal to match rules registered before
    // emission, and the portal answers CreateSession in ~3 ms (measured
    // live): subscribing after the method reply loses the race and every
    // start hangs at "Session creation requested..." until the watchdog.
    // The subscription must therefore exist from construction, before any
    // portal traffic — not per reply.
    WaylandPortalCapture capture;
    EXPECT_TRUE(responseSubscribed(capture));
}

TEST_F(WaylandPortalCaptureTest, LateCreateReplyCannotReplaceRetriedRequest) {
    WaylandPortalCapture capture;
    arm(capture, 4, "/org/freedesktop/portal/desktop/request/new");
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    deliverOldCreateReply(capture, 2);
    EXPECT_EQ(pendingPath(capture), "/org/freedesktop/portal/desktop/request/new");
    EXPECT_EQ(errors.count(), 0);
}

TEST_F(WaylandPortalCaptureTest, CancelStopsWatchdogAndInvalidatesOldReply) {
    WaylandPortalCapture capture;
    arm(capture, 6, "/org/freedesktop/portal/desktop/request/old");
    cancel(capture);
    EXPECT_EQ(generation(capture), 7u);
    EXPECT_FALSE(watchdogActive(capture));
    EXPECT_TRUE(pendingPath(capture).isEmpty());

    arm(capture, 8, "/org/freedesktop/portal/desktop/request/new");
    deliverOldCreateReply(capture, 6);
    EXPECT_EQ(pendingPath(capture), "/org/freedesktop/portal/desktop/request/new");
}

TEST_F(WaylandPortalCaptureTest, RealBusResponsesAdvanceCreateSelectAndStart) {
    if (!startFake())
        GTEST_SKIP() << "requires private dbus-run-session bus";
    WaylandPortalCapture capture;
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    capture.requestScreenShare();
    ASSERT_TRUE(waitUntil([&] { return !pendingPath(capture).isEmpty(); }));
    const QString create = pendingPath(capture);
    control("Respond", {create, 0u, QVariantMap{{"session_handle", "/test/session"}}});
    ASSERT_TRUE(waitUntil(
        [&] { return !pendingPath(capture).isEmpty() && pendingPath(capture) != create; }));
    const QString select = pendingPath(capture);
    control("Respond", {select, 0u, QVariantMap{}});
    ASSERT_TRUE(waitUntil(
        [&] { return !pendingPath(capture).isEmpty() && pendingPath(capture) != select; }));
    control("Respond", {pendingPath(capture), 0u, QVariantMap{}});
    ASSERT_TRUE(waitUntil([&] { return errors.count() == 1; }));
    EXPECT_TRUE(errors.first()[0].toString().contains("No PipeWire streams"));
    EXPECT_FALSE(starting(capture));
    EXPECT_FALSE(watchdogActive(capture));
}

TEST_F(WaylandPortalCaptureTest, ResponseBeforeMethodReplyAdvancesEveryStage) {
    if (!startFake())
        GTEST_SKIP() << "requires private dbus-run-session bus";
    for (const QString &stage :
         {QString("CreateSession"), QString("SelectSources"), QString("Start")}) {
        SCOPED_TRACE(stage.toStdString());
        control("Configure", {stage + "EarlyHold"});
        WaylandPortalCapture capture;
        QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
        capture.requestScreenShare();
        if (stage != "CreateSession") {
            const QString create = pendingPath(capture);
            control("Respond", {create, 0u, QVariantMap{{"session_handle", "/test/session"}}});
            ASSERT_TRUE(waitUntil(
                [&] { return !pendingPath(capture).isEmpty() && pendingPath(capture) != create; }));
            if (stage == "Start")
                control("Respond", {pendingPath(capture), 0u, QVariantMap{}});
        }
        ASSERT_TRUE(waitUntil([] { return control("HasHeld", {}).arguments().value(0).toBool(); }));
        if (stage == "Start") {
            ASSERT_TRUE(waitUntil([&] { return errors.count() == 1; }));
            EXPECT_TRUE(errors.first()[0].toString().contains("No PipeWire streams"));
        } else {
            ASSERT_TRUE(waitUntil([&] {
                return stage == "CreateSession" ? captureStageIsSelect(capture)
                                                : captureStageIsStart(capture);
            }));
        }
        const QString advanced = pendingPath(capture);
        control("ReleaseHeld", {});
        control("HasHeld", {});
        QCoreApplication::processEvents();
        EXPECT_EQ(pendingPath(capture), advanced); // Late reply cannot roll back the stage.
        capture.stopCapture();
    }
}

TEST_F(WaylandPortalCaptureTest, TimedOutRequestResponseCannotConsumeRetry) {
    if (!startFake())
        GTEST_SKIP() << "requires private dbus-run-session bus";
    WaylandPortalCapture capture;
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    capture.requestScreenShare();
    ASSERT_TRUE(waitUntil([&] { return !pendingPath(capture).isEmpty(); }));
    const QString old = pendingPath(capture);
    timeout(capture);
    ASSERT_EQ(errors.count(), 1);
    capture.requestScreenShare();
    ASSERT_TRUE(waitUntil([&] { return !pendingPath(capture).isEmpty(); }));
    const QString current = pendingPath(capture);
    control("Respond", {old, 0u, QVariantMap{{"session_handle", "/test/old"}}});
    QCoreApplication::processEvents();
    EXPECT_EQ(pendingPath(capture), current);
    control("Respond", {current, 1u, QVariantMap{}});
    ASSERT_TRUE(waitUntil([&] { return errors.count() == 2; }));
    EXPECT_FALSE(starting(capture));
}

TEST_F(WaylandPortalCaptureTest, EmptyMethodReplyClearsGuardAndAllowsRetry) {
    if (!startFake())
        GTEST_SKIP() << "requires private dbus-run-session bus";
    control("Configure", {"CreateSessionEmpty"});
    WaylandPortalCapture capture;
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    capture.requestScreenShare();
    ASSERT_TRUE(waitUntil([&] { return errors.count() == 1; }));
    EXPECT_FALSE(starting(capture));
    EXPECT_FALSE(watchdogActive(capture));
    control("Configure", {""});
    capture.requestScreenShare();
    ASSERT_TRUE(waitUntil([&] { return !pendingPath(capture).isEmpty(); }));
}

TEST_F(WaylandPortalCaptureTest, HeldMethodReplyCannotReplaceNewAttempt) {
    if (!startFake())
        GTEST_SKIP() << "requires private dbus-run-session bus";
    control("Configure", {"CreateSessionHold"});
    WaylandPortalCapture capture;
    capture.requestScreenShare();
    ASSERT_TRUE(waitUntil([] {
        const auto reply = control("HasHeld", {});
        return !reply.arguments().isEmpty() && reply.arguments().first().toBool();
    }));
    timeout(capture);
    control("Configure", {""});
    capture.requestScreenShare();
    ASSERT_TRUE(waitUntil([&] { return !pendingPath(capture).isEmpty(); }));
    const QString current = pendingPath(capture);
    control("ReleaseHeld", {});
    // A round-trip on the same sender plus an event-loop turn delivers the
    // old method reply before checking whether it stole the current path.
    control("HasHeld", {});
    QCoreApplication::processEvents();
    EXPECT_EQ(pendingPath(capture), current);
    control("Respond", {current, 1u, QVariantMap{}});
    ASSERT_TRUE(waitUntil([&] { return !starting(capture); }));
}

TEST_F(WaylandPortalCaptureTest, SelectMethodErrorStopsWatchdogAndAllowsRetry) {
    if (!startFake())
        GTEST_SKIP() << "requires private dbus-run-session bus";
    control("Configure", {"SelectSourcesError"});
    WaylandPortalCapture capture;
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    capture.requestScreenShare();
    ASSERT_TRUE(waitUntil([&] { return !pendingPath(capture).isEmpty(); }));
    control("Respond",
            {pendingPath(capture), 0u, QVariantMap{{"session_handle", "/test/session"}}});
    ASSERT_TRUE(waitUntil([&] { return errors.count() == 1; }));
    EXPECT_FALSE(starting(capture));
    EXPECT_FALSE(watchdogActive(capture));
    control("Configure", {""});
    capture.requestScreenShare();
    ASSERT_TRUE(waitUntil([&] { return !pendingPath(capture).isEmpty(); }));
}

TEST_F(WaylandPortalCaptureTest, SlowPortalSelectionDoesNotProveRestoreTokenStale) {
    if (!startFake())
        GTEST_SKIP() << "requires private dbus-run-session bus";
    {
        // First-ever authorization: no token, so a slow portal picker is the
        // user's own action and must not be mistaken for an invalid token.
        WaylandPortalCapture capture;
        capture.requestScreenShare();
        ASSERT_TRUE(waitUntil([&] { return !pendingPath(capture).isEmpty(); }));
        const QString create = pendingPath(capture);
        control("Respond", {create, 0u, QVariantMap{{"session_handle", "/test/session"}}});
        ASSERT_TRUE(waitUntil(
            [&] { return !pendingPath(capture).isEmpty() && pendingPath(capture) != create; }));
        EXPECT_TRUE(watchdogActive(capture));
        capture.stopCapture();
    }
    {
        WaylandPortalCapture capture;
        restore(capture);
        QSignalSpy stale(&capture, &IVideoCaptureSource::restoreTokenStale);
        capture.requestScreenShare();
        ASSERT_TRUE(waitUntil([&] { return !pendingPath(capture).isEmpty(); }));
        const QString create = pendingPath(capture);
        control("Respond", {create, 0u, QVariantMap{{"session_handle", "/test/session"}}});
        ASSERT_TRUE(waitUntil(
            [&] { return !pendingPath(capture).isEmpty() && pendingPath(capture) != create; }));
        QTest::qWait(1600);
        EXPECT_TRUE(starting(capture));
        EXPECT_TRUE(watchdogActive(capture));
        EXPECT_EQ(stale.count(), 0); // A slow reply is not proof of a visible picker.
        const auto select = pendingPath(capture);
        control("Respond",
                {pendingPath(capture), 0u, QVariantMap{{"restore_token", "fresh-token"}}});
        ASSERT_TRUE(waitUntil(
            [&] { return !pendingPath(capture).isEmpty() && pendingPath(capture) != select; }));
        EXPECT_EQ(stale.count(), 0);
        capture.stopCapture();
    }
}

TEST_F(WaylandPortalCaptureTest, UnansweredSavedRestoreTimesOutWithoutReauthorization) {
    if (!startFake())
        GTEST_SKIP() << "requires private dbus-run-session bus";
    WaylandPortalCapture capture;
    restore(capture);
    QSignalSpy stale(&capture, &IVideoCaptureSource::restoreTokenStale);
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    capture.requestScreenShare();
    ASSERT_TRUE(waitUntil([&] { return !pendingPath(capture).isEmpty(); }));
    const QString create = pendingPath(capture);
    control("Respond", {create, 0u, QVariantMap{{"session_handle", "/test/session"}}});
    ASSERT_TRUE(waitUntil(
        [&] { return !pendingPath(capture).isEmpty() && pendingPath(capture) != create; }));
    // The portal never answers: terminate at the normal startup deadline, but
    // do not infer a revoked token (or a visible picker) solely from elapsed time.
    ASSERT_TRUE(watchdogActive(capture));
    timeout(capture);
    ASSERT_TRUE(waitUntil([&] { return errors.count() == 1; }));
    EXPECT_EQ(stale.count(), 0);
    EXPECT_FALSE(starting(capture));
    EXPECT_FALSE(watchdogActive(capture));
    EXPECT_TRUE(pendingPath(capture).isEmpty());
    EXPECT_EQ(control("SessionCloseCount", {}).arguments().value(0).toInt(), 1);
}

class PortalRestoreRejectionTest : public WaylandPortalCaptureTest,
                                   public ::testing::WithParamInterface<bool> {};
TEST_P(PortalRestoreRejectionTest, RejectionClosesRequestAndWaitsWithoutRetry) {
    if (!startFake())
        GTEST_SKIP() << "requires private dbus-run-session bus";
    WaylandPortalCapture capture;
    restore(capture);
    QSignalSpy stale(&capture, &IVideoCaptureSource::restoreTokenStale);
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    capture.requestScreenShare();
    ASSERT_TRUE(waitUntil([&] { return !pendingPath(capture).isEmpty(); }));
    const QString create = pendingPath(capture);
    control("Respond", {create, 0u, QVariantMap{{"session_handle", "/test/session"}}});
    ASSERT_TRUE(waitUntil(
        [&] { return !pendingPath(capture).isEmpty() && pendingPath(capture) != create; }));
    if (GetParam()) {
        const auto select = pendingPath(capture);
        control("Respond", {select, 0u, QVariantMap{}});
        ASSERT_TRUE(waitUntil(
            [&] { return captureStageIsStart(capture) && pendingPath(capture) != select; }));
    }
    const auto rejected = pendingPath(capture);
    control("Respond", {rejected, 1u, QVariantMap{}});
    ASSERT_TRUE(waitUntil([&] { return stale.count() == 1; }));
    EXPECT_EQ(stale.first()[0].toString(), "saved-token");
    EXPECT_EQ(errors.count(), 0);
    EXPECT_FALSE(starting(capture));
    EXPECT_TRUE(pendingPath(capture).isEmpty());
    EXPECT_FALSE(watchdogActive(capture));
    ASSERT_TRUE(waitUntil(
        [&] { return control("SessionCloseCount", {}).arguments().value(0).toInt() == 1; }));
    control("Respond", {rejected, 0u, QVariantMap{{"restore_token", "late-token"}}});
    QTest::qWait(50);
    EXPECT_EQ(stale.count(), 1);
    EXPECT_EQ(control("RequestCount", {"CreateSession"}).arguments().value(0).toInt(), 1);
    EXPECT_EQ(control("RequestCount", {"Start"}).arguments().value(0).toInt(), GetParam() ? 1 : 0);
}
INSTANTIATE_TEST_SUITE_P(SelectAndStart, PortalRestoreRejectionTest, ::testing::Bool());

class PortalConsumedRestoreTest : public WaylandPortalCaptureTest,
                                  public ::testing::WithParamInterface<int> {};
TEST_P(PortalConsumedRestoreTest, AbortedRestoreSpendsPermissionAndLateRepliesCannotRenewIt) {
    // Select reject/cancel, Start reject/cancel, local Stop, timeout, portal
    // closure, and local Stop before SelectSources responds.
    if (!startFake())
        GTEST_SKIP() << "requires private dbus-run-session bus";
    const int scenario = GetParam();
    ASSERT_EQ(control("EnableTokenStore", {QStringList{"saved-token", "other-game-token"}}).type(),
              QDBusMessage::ReplyMessage);
    WaylandPortalCapture capture;
    QSignalSpy updated(&capture, &IVideoCaptureSource::restoreTokenUpdated);
    QSignalSpy stale(&capture, &IVideoCaptureSource::restoreTokenStale);
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    ASSERT_TRUE(beginTokenRestore(capture, "saved-token", "/test/session"));
    EXPECT_FALSE(control("TokenAvailable", {"saved-token"}).arguments().value(0).toBool());
    EXPECT_FALSE(control("NeedsSelection", {"/test/session"}).arguments().value(0).toBool());
    if (scenario >= 2 && scenario != 7)
        ASSERT_TRUE(advanceToStart(capture));
    const auto abandoned = pendingPath(capture);
    if (scenario <= 3) {
        control("Respond", {abandoned, scenario % 2 ? 1u : 2u, QVariantMap{}});
        ASSERT_TRUE(waitUntil([&] { return stale.size() == 1; }));
    } else if (scenario == 5) {
        timeout(capture);
        ASSERT_TRUE(waitUntil([&] { return errors.size() == 1; }));
    } else if (scenario == 6) {
        control("CloseSession", {"/test/session"});
        ASSERT_TRUE(waitUntil([&] { return errors.size() == 1; }));
    } else {
        capture.stopCapture();
    }
    EXPECT_FALSE(starting(capture));
    capture.stopCapture();
    if (scenario != 6)
        ASSERT_TRUE(waitUntil(
            [&] { return control("SessionCloseCount", {}).arguments().value(0).toInt() >= 1; }));
    EXPECT_EQ(updated.size(), 0);
    EXPECT_FALSE(control("TokenAvailable", {"saved-token"}).arguments().value(0).toBool());
    EXPECT_TRUE(control("TokenAvailable", {"other-game-token"}).arguments().value(0).toBool());

    // A new attempt using the unchanged local text needs explicit selection.
    WaylandPortalCapture retry;
    QSignalSpy retryUpdated(&retry, &IVideoCaptureSource::restoreTokenUpdated);
    ASSERT_TRUE(beginTokenRestore(retry, "saved-token", "/test/retry"));
    EXPECT_TRUE(control("NeedsSelection", {"/test/retry"}).arguments().value(0).toBool());
    // An old success cannot mint a grant or overwrite the current attempt.
    control("Respond", {abandoned, 0u, QVariantMap{{"restore_token", "late-token"}}});
    QTest::qWait(30);
    EXPECT_EQ(updated.size(), 0);
    EXPECT_EQ(retryUpdated.size(), 0);
    EXPECT_FALSE(control("TokenAvailable", {"late-token"}).arguments().value(0).toBool());
    EXPECT_TRUE(captureStageIsSelect(retry));
    retry.stopCapture();
}
INSTANTIATE_TEST_SUITE_P(ConsumedRestoreFailures, PortalConsumedRestoreTest,
                         ::testing::Range(0, 8));

class PortalRenewedRestoreTest : public WaylandPortalCaptureTest,
                                 public ::testing::WithParamInterface<bool> {};
TEST_P(PortalRenewedRestoreTest, AcceptedStartRenewsBeforeNativeSetupAndCanBeRestoredAgain) {
    if (!startFake())
        GTEST_SKIP() << "requires private dbus-run-session bus";
    control("EnableTokenStore", {QStringList{"saved-token", "other-game-token"}});
    const QString returned = GetParam() ? "renewed-token" : "saved-token";
    WaylandPortalCapture capture;
    QSignalSpy updated(&capture, &IVideoCaptureSource::restoreTokenUpdated);
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    ASSERT_TRUE(beginTokenRestore(capture, "saved-token", "/test/session"));
    ASSERT_TRUE(advanceToStart(capture));
    EXPECT_FALSE(control("TokenAvailable", {"saved-token"}).arguments().value(0).toBool());
    // Backend acceptance renews permission independently of subsequent native
    // setup. Missing streams intentionally stops before touching any PipeWire.
    control("Respond", {pendingPath(capture), 0u, QVariantMap{{"restore_token", returned}}});
    ASSERT_TRUE(waitUntil([&] { return updated.size() == 1 && errors.size() == 1; }));
    EXPECT_EQ(updated.first()[0].toString(), returned);
    EXPECT_TRUE(control("TokenAvailable", {returned}).arguments().value(0).toBool());
    EXPECT_EQ(control("TokenAvailable", {"saved-token"}).arguments().value(0).toBool(),
              !GetParam());
    capture.stopCapture();
    ASSERT_TRUE(waitUntil(
        [&] { return control("SessionCloseCount", {}).arguments().value(0).toInt() >= 1; }));
    EXPECT_TRUE(control("TokenAvailable", {returned}).arguments().value(0).toBool());
    WaylandPortalCapture retry;
    ASSERT_TRUE(beginTokenRestore(retry, returned, "/test/retry"));
    EXPECT_FALSE(control("NeedsSelection", {"/test/retry"}).arguments().value(0).toBool());
    EXPECT_FALSE(control("TokenAvailable", {returned}).arguments().value(0).toBool());
    EXPECT_TRUE(control("TokenAvailable", {"other-game-token"}).arguments().value(0).toBool());
    retry.stopCapture();
}
INSTANTIATE_TEST_SUITE_P(SameAndReplacementIdentifier, PortalRenewedRestoreTest, ::testing::Bool());

TEST_F(WaylandPortalCaptureTest, ConcurrentRestoreFailureCannotRenewOrWithdrawAnotherToken) {
    if (!startFake())
        GTEST_SKIP() << "requires private dbus-run-session bus";
    control("EnableTokenStore", {QStringList{"first-token", "second-token"}});
    WaylandPortalCapture first, second;
    QSignalSpy firstUpdated(&first, &IVideoCaptureSource::restoreTokenUpdated);
    QSignalSpy firstStale(&first, &IVideoCaptureSource::restoreTokenStale);
    QSignalSpy secondUpdated(&second, &IVideoCaptureSource::restoreTokenUpdated);
    ASSERT_TRUE(beginTokenRestore(first, "first-token", "/test/session"));
    ASSERT_TRUE(advanceToStart(first));
    const auto failedRequest = pendingPath(first);
    ASSERT_TRUE(beginTokenRestore(second, "second-token", "/test/retry"));
    ASSERT_TRUE(advanceToStart(second));
    control("Respond", {pendingPath(second), 0u, QVariantMap{{"restore_token", "second-renewed"}}});
    ASSERT_TRUE(waitUntil([&] { return secondUpdated.size() == 1; }));
    control("Respond", {failedRequest, 1u, QVariantMap{}});
    ASSERT_TRUE(waitUntil([&] { return firstStale.size() == 1; }));
    first.stopCapture();
    control("Respond", {failedRequest, 0u, QVariantMap{{"restore_token", "late-first"}}});
    QTest::qWait(30);
    EXPECT_EQ(firstUpdated.size(), 0);
    EXPECT_EQ(secondUpdated.size(), 1);
    EXPECT_FALSE(control("TokenAvailable", {"first-token"}).arguments().value(0).toBool());
    EXPECT_FALSE(control("TokenAvailable", {"late-first"}).arguments().value(0).toBool());
    EXPECT_TRUE(control("TokenAvailable", {"second-renewed"}).arguments().value(0).toBool());
    second.stopCapture();
}

TEST_F(WaylandPortalCaptureTest, SuccessfulCreateWithoutSessionHandleFailsCleanly) {
    if (!startFake())
        GTEST_SKIP() << "requires private dbus-run-session bus";
    WaylandPortalCapture capture;
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    capture.requestScreenShare();
    ASSERT_TRUE(waitUntil([&] { return !pendingPath(capture).isEmpty(); }));
    control("Respond", {pendingPath(capture), 0u, QVariantMap{}});
    ASSERT_TRUE(waitUntil([&] { return errors.count() == 1; }));
    EXPECT_TRUE(errors.first()[0].toString().contains("no session handle"));
    EXPECT_FALSE(starting(capture));
    EXPECT_FALSE(watchdogActive(capture));
    timeout(capture);
    EXPECT_EQ(errors.count(), 1); // No later duplicate terminal error.
}

TEST_F(WaylandPortalCaptureTest, StopDuringSourceSelectionIgnoresOldResponse) {
    if (!startFake())
        GTEST_SKIP() << "requires private dbus-run-session bus";
    WaylandPortalCapture capture;
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    capture.requestScreenShare();
    ASSERT_TRUE(waitUntil([&] { return !pendingPath(capture).isEmpty(); }));
    const QString create = pendingPath(capture);
    control("Respond", {create, 0u, QVariantMap{{"session_handle", "/test/session"}}});
    ASSERT_TRUE(waitUntil(
        [&] { return !pendingPath(capture).isEmpty() && pendingPath(capture) != create; }));
    const QString select = pendingPath(capture);
    capture.stopCapture();
    ASSERT_TRUE(waitUntil([] {
        const auto reply = control("SessionCloseCount", {});
        return !reply.arguments().isEmpty() && reply.arguments().first().toInt() == 1;
    }));
    control("Respond", {select, 0u, QVariantMap{}});
    control("HasHeld", {});
    QCoreApplication::processEvents();
    EXPECT_EQ(errors.count(), 0);
    EXPECT_FALSE(starting(capture));
    EXPECT_FALSE(watchdogActive(capture));
    EXPECT_TRUE(pendingPath(capture).isEmpty());
}

// Exercise method failures at every asynchronous stage, not just CreateSession
// and SelectSources. A retry must advance through a real bus response, and a
// session already created must be closed exactly once.
class PortalMethodFailureTest
    : public WaylandPortalCaptureTest,
      public ::testing::WithParamInterface<std::tuple<const char *, const char *>> {};

TEST_P(PortalMethodFailureTest, ClearsAttemptClosesSessionAndAllowsRetry) {
    if (!startFake())
        GTEST_SKIP() << "requires private dbus-run-session bus";
    const auto [stageName, failureName] = GetParam();
    const QString stage = QString::fromLatin1(stageName);
    control("Configure", {stage + QString::fromLatin1(failureName)});
    WaylandPortalCapture capture;
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    QSignalSpy started(&capture, &IVideoCaptureSource::captureStarted);
    capture.requestScreenShare();
    if (stage != "CreateSession") {
        const QString create = pendingPath(capture);
        control("Respond", {create, 0u, QVariantMap{{"session_handle", "/test/session"}}});
        if (stage == "Start") {
            ASSERT_TRUE(waitUntil([&] { return captureStageIsSelect(capture); }));
            control("Respond", {pendingPath(capture), 0u, QVariantMap{}});
        }
    }
    ASSERT_TRUE(waitUntil([&] { return errors.count() == 1; }));
    EXPECT_FALSE(starting(capture));
    EXPECT_FALSE(watchdogActive(capture));
    EXPECT_TRUE(pendingPath(capture).isEmpty());
    EXPECT_EQ(started.count(), 0);
    const int expectedCloses = stage == "CreateSession" ? 0 : 1;
    ASSERT_TRUE(waitUntil([&] {
        return control("SessionCloseCount", {}).arguments().value(0).toInt() == expectedCloses;
    }));
    timeout(capture);
    EXPECT_EQ(errors.count(), 1); // No duplicate error after terminal failure.
    control("Configure", {""});
    capture.requestScreenShare();
    ASSERT_TRUE(waitUntil([&] { return !pendingPath(capture).isEmpty(); }));
    // Prove the retry advances, rather than merely exposing a predicted path.
    const QString retry = pendingPath(capture);
    control("Respond", {retry, 0u, QVariantMap{{"session_handle", "/test/session"}}});
    ASSERT_TRUE(waitUntil([&] { return captureStageIsSelect(capture); }));
    EXPECT_EQ(errors.count(), 1);
    capture.stopCapture();
    ASSERT_TRUE(waitUntil([&] {
        return control("SessionCloseCount", {}).arguments().value(0).toInt() == expectedCloses + 1;
    }));
}

INSTANTIATE_TEST_SUITE_P(EveryStage, PortalMethodFailureTest,
                         ::testing::Combine(::testing::Values("CreateSession", "SelectSources",
                                                              "Start"),
                                            ::testing::Values("Error", "Empty", "WrongType")));

TEST_F(WaylandPortalCaptureTest, StartRejectionOfSavedTokenCannotRestartPickerOrConsumeRetry) {
    if (!startFake())
        GTEST_SKIP() << "requires private dbus-run-session bus";
    WaylandPortalCapture capture;
    restore(capture);
    QSignalSpy stale(&capture, &IVideoCaptureSource::restoreTokenStale);
    QSignalSpy errors(&capture, &IVideoCaptureSource::captureError);
    QSignalSpy started(&capture, &IVideoCaptureSource::captureStarted);
    capture.requestScreenShare();
    control("Respond",
            {pendingPath(capture), 0u, QVariantMap{{"session_handle", "/test/session"}}});
    ASSERT_TRUE(waitUntil([&] { return captureStageIsSelect(capture); }));
    control("Respond", {pendingPath(capture), 0u, QVariantMap{}});
    ASSERT_TRUE(waitUntil([&] { return captureStageIsStart(capture); }));
    const QString rejected = pendingPath(capture);
    control("Respond", {rejected, 2u, QVariantMap{}});
    ASSERT_TRUE(waitUntil([&] { return stale.count() == 1; }));
    EXPECT_EQ(stale.first()[0].toString(), "saved-token");
    EXPECT_FALSE(starting(capture));
    EXPECT_TRUE(pendingPath(capture).isEmpty());
    EXPECT_FALSE(watchdogActive(capture));
    EXPECT_EQ(errors.count(), 0);
    EXPECT_EQ(started.count(), 0);
    // Session retirement is the owner's job on stale-token delivery.
    capture.stopCapture();
    ASSERT_TRUE(waitUntil(
        [] { return control("SessionCloseCount", {}).arguments().value(0).toInt() == 1; }));
    capture.requestScreenShare(); // Explicit new attempt only.
    const QString retry = pendingPath(capture);
    control("Respond", {rejected, 0u, QVariantMap{}});
    control("Respond", {retry, 0u, QVariantMap{{"session_handle", "/test/session"}}});
    ASSERT_TRUE(waitUntil([&] { return captureStageIsSelect(capture); }));
    EXPECT_EQ(stale.count(), 1);
    EXPECT_EQ(errors.count(), 0);
    EXPECT_EQ(started.count(), 0);
}

#include "test_WaylandPortalCapture.moc"

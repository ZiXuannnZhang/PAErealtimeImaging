// V4.3.1 production exit deadlock regression coverage (parent/child harness).
//
// The parent process launches itself with --child <case> under a hard wall-clock
// timeout and an isolated TMP/TEMP directory, so a hung CRT atexit destructor is
// observable as a killed child instead of wedging the test runner.
//
//   Case 1  Reproduce filesaver-stacks.log: QCoreApplication + Source::open on a
//           QTemporaryDir that is removed immediately, then return without any
//           scan::drain / finishReports / shutdownReports call. 10/10 children
//           must exit 0 in < 3 s after the fix; pre-fix the CRT atexit
//           Service::~Service join deadlocks against Qt logging.
//   Case 2  MainWindow::finishWindowClose 5 s timeout path: one open round that
//           never seals keeps drain()/finishReports() false; noteTimeout(),
//           requestShutdownReports(), shutdownReports(3000) must stop the
//           worker in < 1 s and leave exactly one valid .unsettled snapshot.
//   Case 3  Kernel-blocked disk writer: SCAN_CONTROL_TEST holdWriter=true,
//           shutdownReports(250) must time out in [200, 1500] ms, write one
//           .unsettled fallback snapshot, and the child must still exit 0 in
//           < 3 s without CRT atexit deadlock or std::terminate().
//   Case 4  Uninitialized no-op (requestShutdownReports/shutdownReports) and
//           idempotent repeated shutdownReports after a normal drain.
//
// The weak fallbacks keep this test linkable against the pre-fix baseline
// (where the two shutdown APIs do not exist yet) so stage 0 can reproduce the
// hang before production code is modified. The real definitions in
// ScanReport.cpp are strong symbols and override these stubs after the fix.

#include "PaimageAcquisition/ScanReport.h"
#include "PaimageAcquisition/ScanJournal.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStringList>
#include <QTemporaryDir>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

namespace paimage::scan {
__attribute__((weak)) void requestShutdownReports() {}
__attribute__((weak)) bool shutdownReports(int) { return false; }
}

namespace {

using namespace paimage;

int g_failures = 0;

void check(bool condition, const char* what)
{
    if (!condition) {
        std::cerr << "FAIL: " << what << '\n';
        ++g_failures;
    }
}

int childFail(const char* what)
{
    std::cerr << "CHILD_FAIL: " << what << '\n';
    return 1;
}

// ── child modes ─────────────────────────────────────────────────────────

int childCase1(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    {
        auto dir = std::make_unique<QTemporaryDir>(QDir::tempPath() + "/case1-round-XXXXXX");
        if (!dir->isValid()) return childFail("case1 temporary round dir");
        scan::Source source;
        source.config = AcqConfig{};
        source.manual = scan::target(dir->path());
        source.open(1, 1, QStringLiteral("case1"), 1);
        // Delete the target directory while the worker still has the start
        // journal task queued/writing -> Journal::append qWarning at line 316.
        const QString path = dir->path();
        dir->remove();
        if (QDir(path).exists()) return childFail("case1 round dir still exists");
    }
    // Deliberately no scan::drain, finishReports or shutdownReports here.
    std::cout << "case1 child returning without explicit scan teardown\n";
    return 0;
}

int childCase2(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir roundDir(QDir::tempPath() + "/case2-round-XXXXXX");
    if (!roundDir.isValid()) return childFail("case2 round dir");
    scan::Source source;
    source.config = AcqConfig{};
    source.manual = scan::target(roundDir.path());
    // Open but never seal/close the round: waiting/unresolved stays non-empty.
    source.open(11, 2, QStringLiteral("case2"), 2);

    const bool drained = scan::drain(200);
    if (drained) return childFail("case2 drain(200) should be false with open round");
    const bool finished = scan::finishReports();
    if (finished) return childFail("case2 finishReports() should be false with unresolved round");

    scan::noteTimeout();
    const auto start = std::chrono::steady_clock::now();
    scan::requestShutdownReports();
    const bool stopped = scan::shutdownReports(3000);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    if (!stopped) return childFail("case2 shutdownReports(3000) returned false");
    if (elapsed >= 1000) return childFail("case2 shutdownReports(3000) took >= 1000 ms");

    const QDir diagnostics(QDir::tempPath() + "/diagnostics");
    const QStringList files = diagnostics.entryList({"*.unsettled"}, QDir::Files);
    if (files.size() != 1) return childFail("case2 expected exactly one .unsettled snapshot");
    QFile file(diagnostics.filePath(files.first()));
    if (!file.open(QIODevice::ReadOnly)) return childFail("case2 .unsettled unreadable");
    const QJsonObject report = QJsonDocument::fromJson(file.readAll()).object();
    if (report.value("format").toInt() != 2) return childFail("case2 .unsettled format != 2");
    if (report.value("bindings").toArray().isEmpty()) return childFail("case2 .unsettled bindings empty");

    std::cout << "case2 child pass elapsed_ms=" << elapsed
              << " unsettled=" << files.size() << '\n';
    return 0;
}

int childCase3()
{
    // Intentionally no QCoreApplication: this exercises the CRT exit path when
    // the Qt post routine is unavailable and only the immortal singleton keeps
    // the process from joining a permanently blocked worker at atexit.
    QTemporaryDir roundDir(QDir::tempPath() + "/case3-round-XXXXXX");
    if (!roundDir.isValid()) return childFail("case3 round dir");
    scan::holdWriter = true;
    scan::Source source;
    source.config = AcqConfig{};
    source.manual = scan::target(roundDir.path());
    source.open(21, 3, QStringLiteral("case3"), 1);
    // Give the worker time to dequeue the task and enter the holdWriter spin.
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    const auto start = std::chrono::steady_clock::now();
    const bool stopped = scan::shutdownReports(250);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    const bool inRange = elapsed >= 200 && elapsed <= 1500;
    bool ok = true;
    if (stopped) { std::cerr << "FAIL: case3 shutdownReports returned true while holdWriter held\n"; ok = false; }
    if (!inRange) {
        std::cerr << "FAIL: case3 shutdownReports(250) elapsed_ms=" << elapsed
                  << " outside [200, 1500]\n";
        ok = false;
    }
    const QDir diagnostics(QDir::tempPath() + "/diagnostics");
    const QStringList files = diagnostics.entryList({"*.unsettled"}, QDir::Files);
    if (files.size() != 1) {
        std::cerr << "FAIL: case3 expected exactly one .unsettled snapshot, got "
                  << files.size() << '\n';
        ok = false;
    } else {
        QFile file(diagnostics.filePath(files.first()));
        if (!file.open(QIODevice::ReadOnly)) {
            std::cerr << "FAIL: case3 .unsettled unreadable\n";
            ok = false;
        } else {
            const QJsonObject report = QJsonDocument::fromJson(file.readAll()).object();
            if (report.value("format").toInt() != 2 ||
                report.value("bindings").toArray().isEmpty()) {
                std::cerr << "FAIL: case3 .unsettled invalid fallback snapshot\n";
                ok = false;
            }
        }
    }
    // Deliberately leave holdWriter=true and return directly; the process must
    // exit 0 without joining the worker or terminating on a joinable thread.
    std::cout << "case3 child returning with writer still held elapsed_ms=" << elapsed << '\n';
    return ok ? 0 : 1;
}

int childCase4a(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    const auto start = std::chrono::steady_clock::now();
    scan::requestShutdownReports();
    const bool stopped = scan::shutdownReports(100);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    if (!stopped) return childFail("case4a uninitialized shutdownReports(100) returned false");
    if (elapsed >= 50) return childFail("case4a uninitialized shutdownReports took >= 50 ms");
    std::cout << "case4a child pass uninitialized elapsed_ms=" << elapsed << '\n';
    return 0;
}

int childCase4b(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    scan::initializeReports();
    if (!scan::drain(1000)) return childFail("case4b initialized drain(1000) failed");
    const bool first = scan::shutdownReports(1000);
    const bool second = scan::shutdownReports(1000);
    if (!first || !second) return childFail("case4b repeated shutdownReports must be idempotent");
    std::cout << "case4b child pass idempotent first=" << first << " second=" << second << '\n';
    return 0;
}

// ── parent harness ──────────────────────────────────────────────────────

struct ChildRun {
    bool started = false;
    bool timedOut = false;
    int exitCode = -1;
    qint64 elapsedMs = 0;
    QString output;
    std::shared_ptr<QTemporaryDir> tempDir;
    QString tmpRoot;
};

ChildRun runChild(const QString& mode, int timeoutMs)
{
    ChildRun result;
    result.tempDir = std::make_shared<QTemporaryDir>(QDir::tempPath() + "/paer_scan_shutdown_XXXXXX");
    if (!result.tempDir->isValid()) {
        std::cerr << "FAIL: parent could not create isolated temp dir\n";
        ++g_failures;
        return result;
    }
    const QString tmpRoot = result.tempDir->path();
    result.tmpRoot = tmpRoot;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("TMP"), tmpRoot);
    env.insert(QStringLiteral("TEMP"), tmpRoot);
    QProcess process;
    process.setProcessEnvironment(env);
    process.setWorkingDirectory(tmpRoot);
    process.setProcessChannelMode(QProcess::MergedChannels);
    const QString program = QCoreApplication::applicationFilePath();
    QElapsedTimer timer;
    timer.start();
    process.start(program, {QStringLiteral("--child"), mode});
    result.started = process.waitForStarted(3000);
    if (!result.started) {
        result.elapsedMs = timer.elapsed();
        result.output = QString::fromLocal8Bit(process.readAllStandardOutput());
        std::cerr << "FAIL: child " << mode.toStdString() << " failed to start\n";
        ++g_failures;
        return result;
    }
    if (!process.waitForFinished(timeoutMs)) {
        result.timedOut = true;
        result.elapsedMs = timer.elapsed();
        result.output = QString::fromLocal8Bit(process.readAllStandardOutput());
        process.kill();
        process.waitForFinished(2000);
    } else {
        result.elapsedMs = timer.elapsed();
        result.output = QString::fromLocal8Bit(process.readAllStandardOutput());
    }
    result.exitCode = process.exitCode();
    std::cout << "[child " << mode.toStdString() << "] timedOut=" << result.timedOut
              << " exit=" << result.exitCode
              << " elapsed_ms=" << result.elapsedMs << '\n';
    if (!result.output.isEmpty()) std::cout << result.output.toStdString();
    return result;
}

struct UnsettledCheck {
    int count = 0;
    bool format2 = false;
    bool bindingsNonEmpty = false;
};

UnsettledCheck inspectUnsettled(const QString& tmpRoot)
{
    UnsettledCheck check;
    const QDir diagnostics(tmpRoot + "/diagnostics");
    const QStringList files = diagnostics.entryList({"*.unsettled"}, QDir::Files);
    check.count = files.size();
    if (!files.isEmpty()) {
        QFile file(diagnostics.filePath(files.first()));
        if (file.open(QIODevice::ReadOnly)) {
            const QJsonObject report = QJsonDocument::fromJson(file.readAll()).object();
            check.format2 = report.value("format").toInt() == 2;
            check.bindingsNonEmpty = !report.value("bindings").toArray().isEmpty();
        }
    }
    return check;
}

int runParent(int argc, char** argv)
{
    std::cout << "scan_report_shutdown_test: parent argv0="
              << QCoreApplication::applicationFilePath().toStdString() << '\n';
    Q_UNUSED(argc);
    Q_UNUSED(argv);

    // Case 1: 10 consecutive shutdowns without explicit teardown.
    int case1Pass = 0;
    for (int i = 1; i <= 10; ++i) {
        std::cout << "--- Case 1 iteration " << i << "/10 ---\n";
        const ChildRun run = runChild(QStringLiteral("case1"), 3000);
        const bool ok = run.started && !run.timedOut && run.exitCode == 0 && run.elapsedMs < 3000;
        if (ok) {
            ++case1Pass;
        } else {
            ++g_failures;
            std::cerr << "FAIL: Case1 iteration " << i
                      << " timedOut=" << run.timedOut << " exit=" << run.exitCode
                      << " elapsed_ms=" << run.elapsedMs << '\n';
        }
    }
    std::cout << "Case 1: " << case1Pass << "/10 children exited 0 within 3 s\n";
    check(case1Pass == 10, "Case1 10/10 children exited 0 < 3 s");

    // Case 2: production 5 s timeout path.
    {
        std::cout << "--- Case 2 ---\n";
        const ChildRun run = runChild(QStringLiteral("case2"), 5000);
        check(run.started && !run.timedOut && run.exitCode == 0, "Case2 child exit 0");
        const UnsettledCheck snap = inspectUnsettled(run.tmpRoot);
        std::cout << "Case 2 parent unsettled count=" << snap.count
                  << " format2=" << snap.format2
                  << " bindings=" << snap.bindingsNonEmpty << '\n';
        check(snap.count == 1 && snap.format2 && snap.bindingsNonEmpty,
              "Case2 exactly one valid .unsettled (format 2, bindings non-empty)");
    }

    // Case 3: writer permanently held; bounded shutdown + clean CRT exit.
    {
        std::cout << "--- Case 3 ---\n";
        const ChildRun run = runChild(QStringLiteral("case3"), 3000);
        check(run.started && !run.timedOut && run.exitCode == 0,
              "Case3 child exited 0 < 3 s with holdWriter held");
        const UnsettledCheck snap = inspectUnsettled(run.tmpRoot);
        std::cout << "Case 3 parent unsettled count=" << snap.count
                  << " format2=" << snap.format2
                  << " bindings=" << snap.bindingsNonEmpty << '\n';
        check(snap.count == 1 && snap.format2 && snap.bindingsNonEmpty,
              "Case3 .unsettled fallback snapshot written");
    }

    // Case 4: uninitialized no-op and idempotent initialized shutdown.
    {
        std::cout << "--- Case 4a ---\n";
        const ChildRun run = runChild(QStringLiteral("case4a"), 2000);
        check(run.started && !run.timedOut && run.exitCode == 0,
              "Case4a uninitialized no-op fast exit 0");
    }
    {
        std::cout << "--- Case 4b ---\n";
        const ChildRun run = runChild(QStringLiteral("case4b"), 3000);
        check(run.started && !run.timedOut && run.exitCode == 0,
              "Case4b idempotent shutdownReports exit 0");
    }

    if (g_failures == 0) {
        std::cout << "scan_report_shutdown_test: ALL PASS\n";
        return 0;
    }
    std::cout << "scan_report_shutdown_test: " << g_failures << " FAILURE(S)\n";
    return 1;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc >= 3 && std::string(argv[1]) == "--child") {
        const std::string mode = argv[2];
        if (mode == "case1") return childCase1(argc, argv);
        if (mode == "case2") return childCase2(argc, argv);
        if (mode == "case3") return childCase3();
        if (mode == "case4a") return childCase4a(argc, argv);
        if (mode == "case4b") return childCase4b(argc, argv);
        std::cerr << "unknown child mode: " << mode << '\n';
        return 2;
    }
    QCoreApplication app(argc, argv);
    return runParent(argc, argv);
}

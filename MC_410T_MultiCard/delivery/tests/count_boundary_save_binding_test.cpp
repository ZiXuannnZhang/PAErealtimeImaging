#include "PaimageAcquisition/AutoSaveRoundCoordinator.h"
#include "PaimageAcquisition/HostOutput.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <deque>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <thread>
#include <tuple>
#include <vector>

using namespace paimage;
using namespace std::chrono_literals;

namespace {

int g_failures = 0;

void check(bool condition, const char* what)
{
    if (!condition) {
        std::cerr << "FAIL: " << what << '\n';
        ++g_failures;
    }
}

template <class F>
bool until(F predicate)
{
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (!predicate() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(1ms);
    return predicate();
}

Frame makeFrame(std::uint64_t session,
                int card,
                std::uint16_t trigger,
                std::int64_t monotonicNs,
                float value)
{
    constexpr int samples = 16;
    auto frame = std::make_shared<CardFrame>();
    frame->measurementSession = session;
    frame->card = card;
    frame->trigger = trigger;
    frame->first = monotonicNs;
    frame->closed = monotonicNs;
    frame->complete = true;
    frame->reason = Decision::Complete;
    frame->bytes.resize(samples * 8);
    const std::int32_t encoded = static_cast<std::int32_t>(value);
    for (int i = 0; i < samples; ++i) {
        std::memcpy(frame->bytes.data() + i * 8, &encoded, sizeof(encoded));
        std::memcpy(frame->bytes.data() + i * 8 + 4, &encoded, sizeof(encoded));
    }
    return frame;
}

TriggerGroupPtr makeGroup(std::uint64_t sessionGen,
                          std::uint64_t roundGeneration,
                          std::uint16_t trigger)
{
    auto group = std::make_shared<TriggerGroup>();
    group->cardId = 0;
    group->triggerSeq = trigger;
    group->sampleCount = 16;
    group->sessionGen = sessionGen;
    group->roundGeneration = roundGeneration;
    group->normalizationApplied = true;
    group->physicalDecision = PhysicalTriggerDecision::LogicalScan;
    group->freqA.assign(16, roundGeneration == 0 ? 1.0f : 2.0f);
    group->freqB.assign(16, roundGeneration == 0 ? 1.0f : 2.0f);
    return group;
}

QString dataFile(const QString& directory, int card, const QString& suffix)
{
    return QDir(directory).filePath(
        QStringLiteral("Card%1_ChA_%2_000.dat").arg(card + 1).arg(suffix));
}

bool hasSize(const QString& path, qint64 expected)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) && file.size() == expected;
}

bool allHalfValues(const QString& path, std::uint16_t expected, int count)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() != count * 2)
        return false;
    const QByteArray bytes = file.readAll();
    for (int i = 0; i < count; ++i) {
        std::uint16_t actual = 0;
        std::memcpy(&actual, bytes.constData() + i * 2, sizeof(actual));
        if (actual != expected)
            return false;
    }
    return true;
}

void drain(FileSaver& saver)
{
    TriggerGroupPtr group;
    while (saver.saveQueue()->try_dequeue(group))
        saver.consumeTriggerGroup(group);
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    // Journals may still reference earlier fixtures after their writers stop.
    std::deque<QTemporaryDir> roots;

    // C1/C2/C4/C6: CountBoundary commits the next data binding before the
    // old final reconstruction callback is supplied.  Two cards deliver the
    // final identity at different times; both old groups resolve to S while
    // the next control + logical identity resolves to S+1.
    {
        auto& root = roots.emplace_back();
        check(root.isValid(), "C1 temporary root");
        AutoSaveRoundCoordinator coordinator;
        coordinator.configure(root.path(), 0);
        const auto initial = coordinator.beginSession(0);
        std::vector<AutoSaveRoundCoordinator::CommitResult> countCommits;
        std::vector<std::unique_ptr<DisplayBuffer>> displays;
        std::vector<std::unique_ptr<FileSaver>> savers;
        std::vector<std::unique_ptr<DataProcessor>> processors;
        std::vector<DataProcessor*> processorPtrs;
        std::vector<FileSaver*> saverPtrs;
        for (int card = 0; card < 2; ++card) {
            displays.push_back(std::make_unique<DisplayBuffer>());
            savers.push_back(std::make_unique<FileSaver>(card));
            savers.back()->setSessionDirResolver([&coordinator](std::uint64_t generation) {
                return coordinator.directoryFor(generation);
            });
            processors.push_back(std::make_unique<DataProcessor>(
                card, nullptr, nullptr, AcqConfig{}));
            processorPtrs.push_back(processors.back().get());
            saverPtrs.push_back(savers.back().get());
        }
        HostOutput output(
            32, 50, processorPtrs, saverPtrs, nullptr, nullptr, 3,
            [&](const PhysicalRoundEvent& event) {
                if (event.kind == PhysicalRoundEvent::Kind::CountBoundary)
                    countCommits.push_back(coordinator.commitBoundary(
                        event.measurementSession, event.roundGeneration,
                        AutoSaveBoundaryKind::Count,
                        QStringLiteral("test_count_boundary")));
            });
        output.setMeasurementSessionBinder([&](std::uint64_t session) {
            const auto binding = coordinator.bindMeasurementSession(session);
            return binding.failed ? AutoSaveRoundCoordinator::kFailedGeneration
                                   : binding.newSessionGen;
        });
        output.setSaveSessionResolver([&](std::uint64_t session,
                                          std::uint64_t round) {
            return coordinator.resolveRound(session, round).sessionGen;
        });
        output.beginSession(501);
        output.start();
        const auto saveGeneration = output.startSaving(initial.directory, 100,
                                                        QStringLiteral("count"));
        check(until([&] { return output.savingApplied(saveGeneration); }),
              "C1 save configuration");

        std::int64_t time = 1000;
        auto send = [&](int card, std::uint16_t trigger, float value) {
            output.card(makeFrame(501, card, trigger, time++, value));
        };
        for (int card = 0; card < 2; ++card)
            send(card, 100, 0); // one shared operational control identity
        send(0, 101, 1);
        send(0, 102, 1);
        send(0, 103, 1); // this card observes CountBoundary first
        // Card 1's same final identity arrives after CountBoundary.
        send(1, 101, 1);
        send(1, 102, 1);
        send(1, 103, 1);

        check(until([&] { return savers[0]->acceptedCount() == 3 &&
                                  savers[1]->acceptedCount() == 3; }),
              "C1 old round saved before next presentation callback");
        check(countCommits.size() == 1 && countCommits.front().committed,
              "C1 CountBoundary committed synchronously");
        const auto count = countCommits.front();
        check(count.oldSessionGen == initial.newSessionGen &&
                  count.newSessionGen == initial.newSessionGen + 1,
              "C1 CountBoundary allocates exactly the next generation");
        check(coordinator.resolveRound(501, 0).sessionGen == initial.newSessionGen &&
                  coordinator.resolveRound(501, 1).sessionGen == count.newSessionGen,
              "C2 old/new round bindings are identity based");

        // No final reconstruction callback has run yet.  The next round can
        // already write because its binding was published by CountBoundary.
        send(0, 200, 0);
        send(1, 200, 0);
        send(0, 201, 2);
        send(0, 202, 2);
        send(1, 201, 2);
        send(1, 202, 2);
        check(until([&] { return savers[0]->acceptedCount() == 5 &&
                                  savers[1]->acceptedCount() == 5; }),
              "C1 next round does not wait for old final frame");
        const auto stopped = output.stopSaving();
        check(until([&] { return output.savingApplied(stopped); }),
              "C1 stop saving");

        for (int card = 0; card < 2; ++card) {
            const QString oldFile = dataFile(initial.directory, card, "count");
            const QString newFile = dataFile(count.directory, card, "count");
            check(hasSize(oldFile, 3 * 16 * 2), "C2 old directory has three groups");
            check(hasSize(newFile, 2 * 16 * 2), "C1 new directory has two groups");
            check(allHalfValues(oldFile, 0x3c00, 3 * 16),
                  "C2 old .dat content is not mixed");
            check(allHalfValues(newFile, 0x4000, 2 * 16),
                  "C1 new .dat content is not mixed");
        }

        // C6: emulate the delayed old final reconstruction.  The old PNG is
        // written to oldDirectory, then presentation applies the committed
        // target without allocating another generation or directory.
        const QString oldRecon = QDir(initial.directory).filePath("recon_png");
        check(QDir().mkpath(oldRecon), "C6 old reconstruction directory");
        QImage oldImage(2, 2, QImage::Format_RGB32);
        oldImage.fill(Qt::white);
        check(oldImage.save(QDir(oldRecon).filePath("old-final.png"), "PNG"),
              "C6 old final PNG uses old directory");
        AutoSavePresentationState presentation;
        check(presentation.apply(initial) == AutoSavePresentationState::ApplyResult::Applied,
              "C6 initial presentation target");
        check(presentation.apply(count) == AutoSavePresentationState::ApplyResult::Applied &&
                  presentation.target().directory == count.directory,
              "C6 final-frame callback applies prepared new target");
        check(coordinator.currentGeneration() == count.newSessionGen &&
                  !QDir(root.path()).exists("003"),
              "C4/C6 final frame does not allocate or skip a generation");

        output.stop();
    }

    // C3: N=1 must bind round zero before the only LogicalScan is stamped;
    // the observer can allocate round one before classify() returns.
    {
        auto& root = roots.emplace_back();
        AutoSaveRoundCoordinator coordinator;
        coordinator.configure(root.path(), 0);
        const auto initial = coordinator.beginSession(0);
        std::vector<AutoSaveRoundCoordinator::CommitResult> commits;
        DisplayBuffer display;
        FileSaver saver(0);
        saver.setSessionDirResolver([&coordinator](std::uint64_t generation) {
            return coordinator.directoryFor(generation);
        });
        AcqConfig config;
        config.acqTimeNs = 64;
        DataProcessor processor(0, nullptr, nullptr, config);
        HostOutput output(32, 50, {&processor}, {&saver}, nullptr, nullptr, 1,
                           [&](const PhysicalRoundEvent& event) {
                               if (event.kind == PhysicalRoundEvent::Kind::CountBoundary)
                                   commits.push_back(coordinator.commitBoundary(
                                       event.measurementSession, event.roundGeneration,
                                       AutoSaveBoundaryKind::Count,
                                       QStringLiteral("test_n1")));
                           });
        output.setMeasurementSessionBinder([&](std::uint64_t session) {
            return coordinator.bindMeasurementSession(session).newSessionGen;
        });
        output.setSaveSessionResolver([&](std::uint64_t session,
                                          std::uint64_t round) {
            return coordinator.resolveRound(session, round).sessionGen;
        });
        output.beginSession(601);
        output.start();
        const auto configured = output.startSaving(initial.directory, 100,
                                                   QStringLiteral("n1"));
        check(until([&] { return output.savingApplied(configured); }),
              "C3 save configuration");
        output.card(makeFrame(601, 0, 10, 1000, 0));
        output.card(makeFrame(601, 0, 11, 1100, 3));
        output.card(makeFrame(601, 0, 20, 1200, 0));
        output.card(makeFrame(601, 0, 21, 1300, 4));
        check(until([&] { return saver.acceptedCount() == 2; }),
              "C3 both N=1 logical scans saved");
        check(commits.size() == 2 &&
                  coordinator.resolveRound(601, 0).sessionGen == initial.newSessionGen &&
                  coordinator.resolveRound(601, 1).sessionGen == commits.front().newSessionGen,
              "C3 N=1 old/new save bindings");
        const auto stopped = output.stopSaving();
        check(until([&] { return output.savingApplied(stopped); }), "C3 stop saving");
        check(hasSize(dataFile(initial.directory, 0, "n1"), 16 * 2) &&
                  hasSize(dataFile(commits.front().directory, 0, "n1"), 16 * 2),
              "C3 N=1 actual files are separated");
        output.stop();
    }

    // C4: three consecutive count-complete rounds keep a stable identity to
    // directory mapping for every card.  The third boundary prepares the
    // next directory, but does not create data in it until that round starts.
    {
        auto& root = roots.emplace_back();
        AutoSaveRoundCoordinator coordinator;
        coordinator.configure(root.path(), 0);
        const auto initial = coordinator.beginSession(651);
        std::vector<AutoSaveRoundCoordinator::CommitResult> commits;
        std::vector<std::unique_ptr<DisplayBuffer>> displays;
        std::vector<std::unique_ptr<FileSaver>> savers;
        std::vector<std::unique_ptr<DataProcessor>> processors;
        std::vector<DataProcessor*> processorPtrs;
        std::vector<FileSaver*> saverPtrs;
        AcqConfig config;
        config.acqTimeNs = 64;
        for (int card = 0; card < 2; ++card) {
            displays.push_back(std::make_unique<DisplayBuffer>());
            savers.push_back(std::make_unique<FileSaver>(card));
            savers.back()->setSessionDirResolver([&coordinator](std::uint64_t generation) {
                return coordinator.directoryFor(generation);
            });
            processors.push_back(std::make_unique<DataProcessor>(
                card, nullptr, nullptr, config));
            processorPtrs.push_back(processors.back().get());
            saverPtrs.push_back(savers.back().get());
        }
        HostOutput output(
            32, 50, processorPtrs, saverPtrs, nullptr, nullptr, 2,
            [&](const PhysicalRoundEvent& event) {
                if (event.kind == PhysicalRoundEvent::Kind::CountBoundary)
                    commits.push_back(coordinator.commitBoundary(
                        event.measurementSession, event.roundGeneration,
                        AutoSaveBoundaryKind::Count,
                        QStringLiteral("test_three_count_rounds")));
            });
        output.setMeasurementSessionBinder([&](std::uint64_t session) {
            const auto binding = coordinator.bindMeasurementSession(session);
            return binding.failed ? AutoSaveRoundCoordinator::kFailedGeneration
                                   : binding.newSessionGen;
        });
        output.setSaveSessionResolver([&](std::uint64_t session,
                                          std::uint64_t round) {
            return coordinator.resolveRound(session, round).sessionGen;
        });
        output.beginSession(651);
        output.start();
        const auto configured = output.startSaving(initial.directory, 100,
                                                   QStringLiteral("c4"));
        check(until([&] { return output.savingApplied(configured); }),
              "C4 save configuration");

        std::int64_t time = 1000;
        int value = 1;
        for (int round = 0; round < 3; ++round, ++value) {
            const std::uint16_t control = static_cast<std::uint16_t>(200 + round * 10);
            for (int card = 0; card < 2; ++card)
                output.card(makeFrame(651, card, control, time++, 0));
            for (int card = 0; card < 2; ++card) {
                output.card(makeFrame(651, card,
                                      static_cast<std::uint16_t>(control + 1),
                                      time++, static_cast<float>(value)));
                output.card(makeFrame(651, card,
                                      static_cast<std::uint16_t>(control + 2),
                                      time++, static_cast<float>(value)));
            }
        }
        check(until([&] { return savers[0]->acceptedCount() == 6 &&
                                  savers[1]->acceptedCount() == 6; }),
              "C4 three rounds saved before presentation callbacks");
        check(commits.size() == 3 && commits[0].committed &&
                  commits[1].committed && commits[2].committed &&
                  commits[0].newSessionGen == initial.newSessionGen + 1 &&
                  commits[1].newSessionGen == initial.newSessionGen + 2 &&
                  commits[2].newSessionGen == initial.newSessionGen + 3,
              "C4 each CountBoundary allocates one next generation");
        const auto stopped = output.stopSaving();
        check(until([&] { return output.savingApplied(stopped); }),
              "C4 stop saving");
        output.stop();

        const std::array<QString, 3> roundDirectories{
            initial.directory, commits[0].directory, commits[1].directory};
        const std::array<std::uint16_t, 3> expectedValues{0x3c00, 0x4000, 0x4200};
        for (int round = 0; round < 3; ++round) {
            for (int card = 0; card < 2; ++card) {
                const QString file = dataFile(roundDirectories[round], card, "c4");
                check(hasSize(file, 2 * 16 * 2),
                      "C4 each round has exactly two logical groups per card");
                check(allHalfValues(file, expectedValues[round], 2 * 16),
                      "C4 round file content is isolated");
            }
            const QString recon = QDir(roundDirectories[round]).filePath("recon_png");
            check(QDir().mkpath(recon), "C4 old final PNG directory prepared");
            QImage image(2, 2, QImage::Format_RGB32);
            image.fill(Qt::white);
            check(image.save(QDir(recon).filePath(
                                 QStringLiteral("round-%1.png").arg(round)), "PNG"),
                  "C4 old final PNG remains in its round directory");
        }
        check(!QDir(root.path()).exists("005"),
              "C4 no extra directory is allocated by final-frame handling");
    }

    // C5: saver backlog is explicitly FIFO-drained after the next binding is
    // committed.  Actual bytes, not only counters, prove no cross-directory
    // mixing.
    {
        auto& root = roots.emplace_back();
        AutoSaveRoundCoordinator coordinator;
        coordinator.configure(root.path(), 0);
        const auto initial = coordinator.beginSession(0);
        coordinator.bindMeasurementSession(701);
        FileSaver saver(0);
        saver.setSessionDirResolver([&](std::uint64_t generation) {
            return coordinator.directoryFor(generation);
        });
        saver.startSaving(initial.directory, 100, QStringLiteral("backlog"));
        const auto oldGen = coordinator.resolveRound(701, 0).sessionGen;
        for (int i = 0; i < 3; ++i)
            saver.saveTriggerGroup(makeGroup(oldGen, 0, 1));
        const auto count = coordinator.commitBoundary(
            701, 1, AutoSaveBoundaryKind::Timeout, QStringLiteral("C9_timeout_backlog"));
        const auto newGen = coordinator.resolveRound(701, 1).sessionGen;
        for (int i = 0; i < 2; ++i)
            saver.saveTriggerGroup(makeGroup(newGen, 1, 2));
        drain(saver);
        saver.stopSaving();
        check(count.committed && oldGen != newGen, "C5 backlog boundary committed");
        check(allHalfValues(dataFile(initial.directory, 0, "backlog"), 0x3c00, 3 * 16),
              "C5 old backlog bytes stay in old directory");
        check(allHalfValues(dataFile(count.directory, 0, "backlog"), 0x4000, 2 * 16),
              "C5 new backlog bytes stay in new directory");
    }

    // C7: delayed presentation callbacks are monotonic and cannot overwrite a
    // newer applied target.  Count commits remain the only allocation points.
    {
        auto& root = roots.emplace_back();
        AutoSaveRoundCoordinator coordinator;
        coordinator.configure(root.path(), 0);
        const auto first = coordinator.beginSession(0);
        coordinator.bindMeasurementSession(801);
        const auto round1 = coordinator.commitBoundary(
            801, 1, AutoSaveBoundaryKind::Count, QStringLiteral("c7-1"));
        const auto round2 = coordinator.commitBoundary(
            801, 2, AutoSaveBoundaryKind::Count, QStringLiteral("c7-2"));
        AutoSavePresentationState presentation;
        check(presentation.apply(first) == AutoSavePresentationState::ApplyResult::Applied,
              "C7 initial target");
        check(presentation.apply(round2) == AutoSavePresentationState::ApplyResult::Applied,
              "C7 newer target applies");
        check(presentation.apply(round1) == AutoSavePresentationState::ApplyResult::Stale,
              "C7 delayed old target is ignored");
        check(presentation.target().sessionGen == round2.newSessionGen &&
                  presentation.target().directory == round2.directory &&
                  coordinator.currentGeneration() == round2.newSessionGen,
              "C7 stale apply cannot roll back or allocate");
    }

    // The boundary callback runs before the final old group is enqueued.
    {
        auto& root = roots.emplace_back();
        AutoSaveRoundCoordinator coordinator;
        coordinator.configure(root.path(), 0);
        const auto first = coordinator.beginSession(0);
        coordinator.setDirectoryPreparer([](const QString&) { return false; });
        FileSaver saver(0);
        saver.setSessionDirResolver([&](auto gen) { return coordinator.directoryFor(gen); });
        AcqConfig config;
        config.acqTimeNs = 64;
        DataProcessor processor(0, nullptr, nullptr, config);
        HostOutput output(32, 50, {&processor}, {&saver}, nullptr, nullptr, 2,
            [&](const PhysicalRoundEvent& event) {
                if (event.kind == PhysicalRoundEvent::Kind::CountBoundary &&
                    coordinator.enabled())
                    coordinator.commitBoundary(event.measurementSession, event.roundGeneration,
                        AutoSaveBoundaryKind::Count, QStringLiteral("test_failed_next_directory"));
            }, 0.0, 0);
        output.setMeasurementSessionBinder([&](auto session) {
            return coordinator.bindMeasurementSession(session).newSessionGen;
        });
        output.setSaveSessionResolver([&](auto session, auto round) {
            return coordinator.resolveRound(session, round).sessionGen;
        });
        output.beginSession(900);
        output.start();
        output.startSaving(first.directory, 100, QStringLiteral("fault"));
        output.card(makeFrame(900, 0, 110, 1000, 1));
        output.card(makeFrame(900, 0, 111, 2000, 2));
        check(coordinator.faulted(), "failed next directory leaves old boundary active");
        output.card(makeFrame(900, 0, 112, 3000, 3));
        const auto stopped = output.stopSaving();
        check(until([&] { return output.savingApplied(stopped); }), "fault stop drained");
        check(saver.savedCount() == 2 &&
              hasSize(dataFile(first.directory, 0, "fault"), 64),
              "fault stop saved exactly the old round including its final group");
        output.stop();
    }

    // C8: timeout uses the same round-aware binding resolver; the next round
    // is routable immediately after the source boundary.
    {
        auto& root = roots.emplace_back();
        AutoSaveRoundCoordinator coordinator;
        coordinator.configure(root.path(), 0);
        const auto initial = coordinator.beginSession(0);
        std::vector<AutoSaveRoundCoordinator::CommitResult> timeoutCommits;
        DisplayBuffer display;
        FileSaver saver(0);
        saver.setSessionDirResolver([&coordinator](std::uint64_t generation) {
            return coordinator.directoryFor(generation);
        });
        AcqConfig config;
        config.acqTimeNs = 64;
        DataProcessor processor(0, nullptr, nullptr, config);
        HostOutput output(32, 50, {&processor}, {&saver}, nullptr, nullptr, 3,
                           [&](const PhysicalRoundEvent& event) {
                               if (event.kind == PhysicalRoundEvent::Kind::TimeoutBoundary)
                                   timeoutCommits.push_back(coordinator.commitBoundary(
                                       event.measurementSession, event.roundGeneration,
                                       AutoSaveBoundaryKind::Timeout,
                                       QStringLiteral("test_timeout")));
                           }, 1.0e-6);
        output.setMeasurementSessionBinder([&](std::uint64_t session) {
            return coordinator.bindMeasurementSession(session).newSessionGen;
        });
        output.setSaveSessionResolver([&](std::uint64_t session,
                                          std::uint64_t round) {
            return coordinator.resolveRound(session, round).sessionGen;
        });
        output.beginSession(901);
        output.start();
        const auto configured = output.startSaving(initial.directory, 100,
                                                   QStringLiteral("timeout"));
        check(until([&] { return output.savingApplied(configured); }),
              "C8 save configuration");
        output.card(makeFrame(901, 0, 100, 1000, 1));
        output.card(makeFrame(901, 0, 101, 1500, 1));
        output.card(makeFrame(901, 0, 102, 1800, 1));
        check(output.pollPhysicalRoundTimeout(20000) && timeoutCommits.size()==1 &&
                  coordinator.resolveRound(901,1).sessionGen==timeoutCommits.front().newSessionGen,
              "Session C9 active timeout publishes binding before next trigger");
        output.card(makeFrame(901, 0, 200, 20000, 0)); // new round control
        output.card(makeFrame(901, 0, 201, 20500, 2));
        output.card(makeFrame(901, 0, 202, 20800, 2));
        check(until([&] { return saver.acceptedCount() == 4; }),
              "C8 timeout next round saved immediately");
        check(timeoutCommits.size() == 1 &&
                  coordinator.resolveRound(901, 0).sessionGen == initial.newSessionGen &&
                  coordinator.resolveRound(901, 1).sessionGen == timeoutCommits.front().newSessionGen,
               "C8 timeout old/new binding");
        const auto stopped = output.stopSaving();
        check(until([&] { return output.savingApplied(stopped); }), "C8 stop saving");
        check(hasSize(dataFile(initial.directory, 0, "timeout"), 2 * 16 * 2) &&
                  hasSize(dataFile(timeoutCommits.front().directory, 0, "timeout"),
                          2 * 16 * 2),
               "C8 timeout actual directories remain split");
        output.stop();
    }

    // C9: auto-save off preserves manual generation=0 semantics.
    {
        auto& root = roots.emplace_back();
        AutoSaveRoundCoordinator coordinator;
        coordinator.configure(root.path(), 0);
        coordinator.beginSession(0);
        coordinator.disable();
        DisplayBuffer display;
        FileSaver saver(0);
        saver.setSessionDirResolver([&coordinator](std::uint64_t generation) {
            return coordinator.directoryFor(generation);
        });
        AcqConfig config;
        config.acqTimeNs = 64;
        DataProcessor processor(0, nullptr, nullptr, config);
        HostOutput output(32, 50, {&processor}, {&saver}, nullptr, nullptr, 1,
                           [&](const PhysicalRoundEvent&) {});
        output.setMeasurementSessionBinder([&](std::uint64_t session) {
            return coordinator.bindMeasurementSession(session).newSessionGen;
        });
        output.setSaveSessionResolver([&](std::uint64_t session,
                                          std::uint64_t round) {
            return coordinator.resolveRound(session, round).sessionGen;
        });
        output.beginSession(1001);
        output.start();
        const auto configured = output.startSaving(root.path(), 100,
                                                   QStringLiteral("manual"));
        check(until([&] { return output.savingApplied(configured); }),
              "C9 manual save configuration");
        output.card(makeFrame(1001, 0, 10, 1000, 5));
        output.card(makeFrame(1001, 0, 11, 1100, 5));
        check(until([&] { return saver.acceptedCount() == 1; }),
              "C9 manual logical scan saved");
        const auto stopped = output.stopSaving();
        check(until([&] { return output.savingApplied(stopped); }), "C9 stop saving");
        check(hasSize(dataFile(root.path(), 0, "manual"), 16 * 2),
              "C9 manual data remains in base directory");
        output.stop();
    }

    // C10: measurement/source lifecycle resets the identity table.  Old
    // bindings are not usable by a new measurement, while the prepared
    // current generation remains available for the new round zero.
    {
        auto& root = roots.emplace_back();
        auto& nextRoot = roots.emplace_back();
        AutoSaveRoundCoordinator coordinator;
        coordinator.configure(root.path(), 0);
        const auto initial = coordinator.beginSession(0);
        coordinator.bindMeasurementSession(1101);
        const auto oldRound = coordinator.commitBoundary(
            1101, 1, AutoSaveBoundaryKind::Count, QStringLiteral("c10-old"));
        check(coordinator.resolveRound(1101, 1).sessionGen == oldRound.newSessionGen,
              "C10 old measurement binding exists before restart");
        const auto newStart = coordinator.bindMeasurementSession(1102);
        check(newStart.committed &&
                  coordinator.resolveRound(1102, 0).sessionGen == newStart.newSessionGen &&
                  coordinator.resolveRound(1101, 0).failed &&
                  coordinator.resolveRound(1101, 0).sessionGen ==
                      AutoSaveRoundCoordinator::kFailedGeneration,
              "C10 new measurement cannot resolve old round binding");
        const auto activeRound = coordinator.bindMeasurementRound(
            1102, 7, QStringLiteral("c10-active-round"));
        check(activeRound.committed &&
                  coordinator.resolveRound(1102, 7).sessionGen == activeRound.newSessionGen,
              "C10 active manual-to-auto transition binds the live round");
        coordinator.bindMeasurementSession(1102); // source restart/resume reset
        check(coordinator.resolveRound(1102, 1).failed,
              "C10 restart clears stale round-one binding");
        coordinator.disable();
        check(coordinator.resolveRound(1102, 0).sessionGen == 0,
              "C10 auto-save off returns manual generation");
        coordinator.configure(nextRoot.path(), 20);
        const auto fresh = coordinator.beginSession(0);
        check(fresh.committed && fresh.newSessionGen == 21 &&
                  coordinator.directoryFor(initial.newSessionGen).isEmpty(),
              "C10 reconfigure starts an isolated directory registry");
    }

    // The GUI can request stop before the other card publishes the old frame.
    for (const bool count : {true, false}) {
        auto& root = roots.emplace_back();
        auto& newRoot = roots.emplace_back();
        AutoSaveRoundCoordinator coordinator;
        coordinator.configure(root.path(), 0);
        const auto initial = coordinator.beginSession(0);
        coordinator.setDirectoryPreparer([](const QString&) { return false; });
        FileSaver a(0), b(1);
        AcqConfig config;
        config.acqTimeNs = 64;
        DataProcessor pa(0, nullptr, nullptr, config), pb(1, nullptr, nullptr, config);
        HostOutput output(32, 50, {&pa, &pb}, {&a, &b}, nullptr, nullptr, 2,
            [&](const PhysicalRoundEvent& event) {
                if (event.kind == PhysicalRoundEvent::Kind::CountBoundary ||
                    event.kind == PhysicalRoundEvent::Kind::TimeoutBoundary) {
                    coordinator.commitBoundary(event.measurementSession, event.roundGeneration,
                        count ? AutoSaveBoundaryKind::Count : AutoSaveBoundaryKind::Timeout, "fault-tail");
                }
            }, 1.0, 0, !count);
        output.setSaveBoundaryFaultProbe([&] { return coordinator.faulted(); });
        output.setMeasurementSessionBinder([&](auto session) {
            return coordinator.bindMeasurementSession(session).newSessionGen;
        });
        output.setSaveSessionResolver([&](auto session, auto round) {
            return coordinator.resolveRound(session, round).sessionGen;
        });
        output.start();
        output.beginSession(777);
        const auto started = output.startSaving(initial.directory, 100, "tail-fault",
                                                coordinator.directoryResolver());
        check(until([&] { return output.savingApplied(started); }), "fault-tail request applied");
        output.card(makeFrame(777, 0, 10, 1000000000LL, 1));
        output.card(makeFrame(777, 1, 10, 1000000000LL, 1));
        if (count)
            output.card(makeFrame(777, 0, 11, 1900000000LL, 2));
        else {
            output.assemblyStarted(1, 777, 11, 1900000000LL);
            check(output.pollPhysicalRoundTimeout(2000000000LL), "fault-tail timeout reached");
        }
        check(coordinator.faulted(), "fault-tail next folder refused");
        const auto stopped = output.stopSaving();
        check(!output.savingApplied(stopped), "old tail defers GUI stop");
        coordinator.disable();
        auto tail = std::const_pointer_cast<CardFrame>(makeFrame(777, 1, 11, 1900000000LL, 2));
        tail->firstIngressId = 11;
        tail->closed = count ? 1910000000LL : 2050000000LL;
        output.card(tail);
        check(until([&] { return output.savingApplied(stopped); }), "old tail and stop settled");
        coordinator.selectManualSave();
        const auto restarted = output.startSaving(newRoot.path(), 100, "next");
        output.card(makeFrame(777, 0, 12, 2200000000LL, 3));
        const auto stoppedAgain = output.stopSaving();
        check(until([&] { return output.savingApplied(stoppedAgain); }), "next request settled");
        check(output.savingApplied(restarted), "next request applied");
        output.stop();
        check(hasSize(dataFile(initial.directory, 0, "tail-fault"), count ? 64 : 32),
              "first card kept its old data");
        check(hasSize(dataFile(initial.directory, 1, "tail-fault"), 64),
              "delayed card kept both old columns");
        check(hasSize(dataFile(newRoot.path(), 0, "next"), 32), "new request has only new data");
    }

    // Drive packet assembly as well as classification. Each trigger spans
    // two datagrams, and the final trigger wraps from 65535 to 0.
    enum class TailCase { Complete, EarlyNext, Expired, Partial, PartialFinal, SessionEnded, AdjacentTimeout, TimeoutSplit };
    for (const auto mode : {TailCase::Complete, TailCase::EarlyNext, TailCase::Expired, TailCase::Partial,
                            TailCase::PartialFinal, TailCase::SessionEnded, TailCase::AdjacentTimeout, TailCase::TimeoutSplit}) {
        const bool adjacentTimeout = mode == TailCase::AdjacentTimeout || mode == TailCase::TimeoutSplit;
        const bool split = mode == TailCase::TimeoutSplit;
        using Outcome = HostOutput::SaveTailOutcome;
        auto& root = roots.emplace_back(); auto& newRoot = roots.emplace_back();
        AutoSaveRoundCoordinator coordinator;
        coordinator.configure(root.path(), 0);
        const auto initial = coordinator.beginSession(0);
        coordinator.setDirectoryPreparer([](const QString&) { return false; });
        FileSaver a(0), b(1);
        for (auto* saver : {&a, &b}) saver->setRawAcquisitionEvidence(32, 4, /*writeSidecar=*/true);
        AcqConfig config;
        constexpr int samples = 200;
        config.acqTimeNs = samples * 4;
        DataProcessor pa(0, nullptr, nullptr, config), pb(1, nullptr, nullptr, config);
        std::vector<std::tuple<int, std::uint16_t, Outcome>> outcomes;
        std::array<FileSaver::SaveResult, 2> settled, nextSettled;
        HostOutput output(32, 50, {&pa, &pb}, {&a, &b}, nullptr, nullptr, 3,
            [&](const PhysicalRoundEvent& event) {
                if (event.kind == PhysicalRoundEvent::Kind::CountBoundary)
                    coordinator.commitBoundary(event.measurementSession, event.roundGeneration,
                        AutoSaveBoundaryKind::Count, "count-tail");
            }, adjacentTimeout ? 0.1 : 0.0, 0);
        RoundIdentity frontendBarrier;
        output.setFrontendBarrierSink([&](auto session, auto generation) {
            frontendBarrier = {session, generation};
        });
        output.setSaveBoundaryFaultProbe([&] { return coordinator.faulted(); });
        output.setMeasurementSessionBinder([&](auto session) {
            return coordinator.bindMeasurementSession(session).newSessionGen;
        });
        output.setSaveSessionResolver([&](auto session, auto round) {
            return coordinator.resolveRound(session, round).sessionGen;
        });
        output.setSaveTailSink([&](auto round, auto trigger, int card, Outcome outcome) {
            check(round == RoundIdentity{778, 0}, "failed Count outcome stays with the old round");
            outcomes.emplace_back(card, trigger, outcome);
        });
        output.beginSession(778);
        output.start();
        const auto started = output.startSaving(initial.directory, split ? 2 : 100, "wrap", coordinator.directoryResolver(),
            [&](const auto& result) { settled.at(result.cardId) = result; });
        check(until([&] { return output.savingApplied(started); }), "source Count request ready");
        SourceCore source({2, samples, 32, 0}, [&](Frame frame) { output.card(frame); },
                          [&](auto seq, const auto& frames, bool startup) { output.sync(seq, frames, startup); });
        source.setAssemblySink([&](int card, auto session, auto ingress, Time first, std::uint16_t trigger) {
            output.assemblyStarted(card, session, ingress, first, trigger);
        });
        source.prepareStart(778);
        source.completeStart(true, 0);
        std::uint64_t ingress = 0;
        constexpr Time ms = 1000000;
        auto send = [&](int card, std::uint16_t seq, int packet, Time time) {
            std::vector<std::uint8_t> bytes(4 + (packet == 0 ? 1440 : 160));
            bytes[0] = std::uint8_t(packet);
            bytes[2] = std::uint8_t(seq);
            bytes[3] = std::uint8_t(seq >> 8);
            const std::int32_t amplitude = 1 + (seq & 7);
            for (std::size_t offset = 4; offset < bytes.size(); offset += 4)
                std::memcpy(bytes.data() + offset, &amplitude, 4);
            return source.ingest(card, bytes.data(), bytes.size(), time * ms, ++ingress);
        };
        auto whole = [&](int card, std::uint16_t seq, Time time) {
            check(send(card, seq, 0, time) == Decision::Accepted, "first raw packet accepted");
            check(send(card, seq, 1, time + 1) == Decision::Accepted, "last raw packet accepted");
        };
        whole(0, 65534, 1000);
        whole(1, 65534, 1001);
        whole(0, 65535, 1003);
        send(1, 65535, 0, 1005);
        if (mode == TailCase::EarlyNext) {
            send(1, 65535, 1, 1006);
            send(1, 1, 0, 1007);
        }
        if (mode == TailCase::PartialFinal) {
            send(1, 65535, 1, 1006);
            check(send(1, 0, 0, 1008) == Decision::Accepted, "final assembly began with one packet");
        }
        if (adjacentTimeout) {
            send(1, 65535, 1, 1006);
            send(1, 1, 0, 1020);
        }
        whole(0, 0, adjacentTimeout ? 1039 : 1010);
        check(coordinator.faulted(), "Count directory creation refused");
        const auto stopped = output.stopSaving();
        coordinator.selectManualSave();
        const auto restarted = output.startSaving(newRoot.path(), 100, "next", {},
            [&](const auto& result) { nextSettled.at(result.cardId) = result; });
        check(!output.savingApplied(stopped), "old request drains before queued restart");

        if (mode == TailCase::Complete) {
            send(1, 65535, 1, 1012);
            whole(1, 0, 1013);
            check(send(1, 65535, 1, 1015) == Decision::RecentTrigger, "duplicate tail packet stays deduplicated");
        } else if (mode == TailCase::EarlyNext) {
            send(1, 1, 1, 1012);
            whole(1, 0, 1013);
        } else if (adjacentTimeout) {
            send(1, 1, 1, 1050);
            check(output.pollPhysicalRoundTimeout(1125 * ms), "adjacent physical Timeout reached");
            check(frontendBarrier == RoundIdentity{778, 2}, "adjacent Timeout advances the frontend");
            whole(1, 0, 1138);
        } else if (mode == TailCase::Partial) {
            whole(1, 0, 1013); // switches off the incomplete previous assembly
            check(send(1, 65535, 1, 1015) == Decision::RecentTrigger, "source rejected the missing packet");
        } else if (mode == TailCase::PartialFinal) {
            source.poll(1108 * ms);
            check(send(1, 0, 1, 1109) == Decision::RecentTrigger, "closed final cannot be admitted twice");
        } else if (mode == TailCase::SessionEnded) {
            output.endSession();
        } else {
            const std::vector<Time> stalledWatermarks{1005 * ms, 1005 * ms};
            output.pollPhysicalRoundTimeout(1005 * ms, &stalledWatermarks, 1112 * ms);
        }
        check(until([&] { return output.savingApplied(restarted); }), "bounded drain releases restart");
        if (mode == TailCase::Expired) {
            send(1, 65535, 1, 1113);
            whole(1, 0, 1114);
        }
        if (mode == TailCase::SessionEnded) {
            source.prepareStart(779);
            output.beginSession(779);
            source.completeStart(true, 0);
        }
        whole(1, 2, adjacentTimeout ? 1141 : 1116);
        const auto done = output.stopSaving();
        check(until([&] { return output.savingApplied(done); }), "new request settles");
        output.stop();

        const auto contains = [&](int card, std::uint16_t trigger, Outcome why) {
            return std::find(outcomes.begin(), outcomes.end(), std::make_tuple(card, trigger, why)) != outcomes.end();
        };
        const auto oldCount = mode == TailCase::Expired || mode == TailCase::SessionEnded ? 1 : 3;
        check(settled[0].confirmed == 3 && settled[1].confirmed == std::uint64_t(oldCount),
              "old request confirms just its own columns");
        check(settled[0].admitted == 3 && settled[0].rejected == 0 &&
              settled[1].admitted == std::uint64_t(oldCount) &&
              settled[1].rejected == (mode == TailCase::EarlyNext || adjacentTimeout ? 1u : 0u),
              "old save counts follow the frame admission decisions");
        check(nextSettled[1].admitted == 1 && nextSettled[1].rejected == 0 && nextSettled[1].confirmed == 1,
              "reopened request owns only its next-round frame");
        check(std::count_if(outcomes.begin(), outcomes.end(), [](const auto& outcome) {
            return std::get<0>(outcome) == 1 && std::get<1>(outcome) == 0;
        }) == 1, "slow card final has exactly one receipt");
        for (const auto lane : {'A', 'B'}) {
            const auto oldPath = QDir(initial.directory).filePath(QString("Card2_Ch%1_wrap_000.dat").arg(QChar(lane)));
            const auto newPath = QDir(newRoot.path()).filePath(QString("Card2_Ch%1_next_000.dat").arg(QChar(lane)));
            check(hasSize(oldPath, (split ? 2 : oldCount) * samples * 2), "old paired lanes match expected Count tail");
            const auto finalPath = split ? QDir(initial.directory).filePath(
                QString("Card2_Ch%1_wrap_001.dat").arg(QChar(lane))) : oldPath;
            if (oldCount == 3 && mode != TailCase::PartialFinal) {
                QFile finalFile(finalPath);
                QByteArray lastColumn(samples * 2, '\0'), expected(samples * 2, '\0');
                for (int sample = 0; sample < samples; ++sample) expected[2 * sample + 1] = 0x3c;
                check(finalFile.open(QIODevice::ReadOnly) && finalFile.seek(split ? 0 : 4 * samples) &&
                      finalFile.read(lastColumn.data(), lastColumn.size()) == lastColumn.size() &&
                      lastColumn == expected, "official Count pair carries the exact last waveform");
            }
            check(allHalfValues(newPath, 0x4200, samples), "restart contains only its own next-round waveform");
        }
        QFile sidecar(dataFile(initial.directory, 1, "wrap") + ".jsonl");
        check(sidecar.open(QIODevice::ReadOnly), "old slow-card evidence sealed");
        sidecar.readLine();
        for (int col = 0; col < oldCount; ++col) {
            if (split && col == 2) {
                check(QJsonDocument::fromJson(sidecar.readLine()).object().value("confirmedColumns").toInt(-1) == 2,
                      "capacity split seals the preceding pair");
                sidecar.close();
                sidecar.setFileName(QDir(initial.directory).filePath("Card2_ChA_wrap_001.dat.jsonl"));
                check(sidecar.open(QIODevice::ReadOnly), "split pair has evidence");
                sidecar.readLine();
            }
            const auto row = QJsonDocument::fromJson(sidecar.readLine()).object();
            check(!row.value("late").toBool(true) && row.value("logicalIndex").toInt(-1) == col &&
                  row.value("triggerSeq").toInt(-1) == (65534 + col) % 65536 &&
                  row.value("complete").toBool() == !((mode == TailCase::Partial && col == 1) ||
                      (mode == TailCase::PartialFinal && col == 2)),
                  "logical indices, wrap and source completeness stay truthful");
            if (mode == TailCase::PartialFinal && col == 2)
                check(row.value("receivedSlots").toInt() == 1 && row.value("expectedSlots").toInt() == 2,
                      "sealed final retains its original missing packet evidence");
        }
        check(QJsonDocument::fromJson(sidecar.readLine()).object().value("confirmedColumns").toInt(-1) == (split ? 1 : oldCount),
              "old slow-card seal follows admitted source frames");
        if (mode == TailCase::Complete) {
            check(contains(1, 65535, Outcome::Admitted) && contains(1, 0, Outcome::Admitted),
                  "slow penultimate and final admissions reported");
        } else if (mode == TailCase::Partial) {
            check(contains(1, 65535, Outcome::SourceIncomplete), "partial source distinguished from save rejection");
        } else if (mode == TailCase::PartialFinal) {
            check(contains(1, 0, Outcome::SourceIncomplete), "incomplete final has its own admitted receipt");
        } else if (mode == TailCase::SessionEnded) {
            check(contains(1, 0, Outcome::SessionEnded) && !contains(1, 0, Outcome::Expired),
                  "session stop does not report expiry");
        } else {
            check(mode == TailCase::Expired ? contains(1, 0, Outcome::Expired) :
                  contains(1, 0, Outcome::Admitted), "old final has a single admission or expiry");
            check(!contains(1, 0, Outcome::SourceMissing), "new-round source does not prove a missing old final");
            if (mode == TailCase::EarlyNext || adjacentTimeout)
                check(contains(1, 1, Outcome::UnverifiedRound), "early next assembly cannot qualify merely by ingress time");
        }
    }

    {
        using Outcome = HostOutput::SaveTailOutcome;
        auto& root = roots.emplace_back();
        AutoSaveRoundCoordinator coordinator;
        coordinator.configure(root.path(), 0);
        const auto initial = coordinator.beginSession(0);
        coordinator.setDirectoryPreparer([](const QString&) { return false; });
        FileSaver a(0), b(1);
        AcqConfig config;
        config.acqTimeNs = 64;
        DataProcessor pa(0, nullptr, nullptr, config), pb(1, nullptr, nullptr, config);
        std::atomic<bool> writerEntered{false}, releaseWriter{false};
        bool queueFull = false;
        HostOutput output(32, 50, {&pa, &pb}, {&a, &b}, nullptr, nullptr, 401,
            [&](const PhysicalRoundEvent& event) {
                if (event.kind == PhysicalRoundEvent::Kind::CountBoundary)
                    coordinator.commitBoundary(event.measurementSession, event.roundGeneration,
                                               AutoSaveBoundaryKind::Count, "count-full");
            }, 0.0, 0);
        output.setSaveBoundaryFaultProbe([&] { return coordinator.faulted(); });
        output.setMeasurementSessionBinder([&](auto session) {
            return coordinator.bindMeasurementSession(session).newSessionGen;
        });
        output.setSaveSessionResolver([&](auto session, auto round) {
            return coordinator.resolveRound(session, round).sessionGen;
        });
        output.setSaveTailSink([&](auto, auto, int card, Outcome outcome) {
            if (card == 1 && outcome == Outcome::QueueFull) queueFull = true;
        });
        output.beginSession(779);
        output.start();
        auto directory = coordinator.directoryResolver();
        const auto started = output.startSaving(initial.directory, 500, "full", [&](auto gen) {
            writerEntered = true;
            until([&] { return releaseWriter.load(); });
            return directory(gen);
        });
        check(until([&] { return output.savingApplied(started); }), "Count queue-full request ready");
        output.card(makeFrame(779, 0, 1, 1000000000, 1));
        check(until([&] { return writerEntered.load(); }), "save worker held at directory lookup");
        for (int trigger = 1; trigger <= 400; ++trigger)
            output.card(makeFrame(779, 1, std::uint16_t(trigger), 1000000000 + trigger, 1));
        output.card(makeFrame(779, 0, 401, 1001000000, 1));
        const auto stopped = output.stopSaving();
        output.card(makeFrame(779, 1, 401, 1002000000, 1));
        check(queueFull && output.stats().saveQueueFull == 1, "tail admission reports full queue separately");
        releaseWriter = true;
        check(until([&] { return output.savingApplied(stopped); }), "queue-full tail releases stop");
        output.stop();
        check(hasSize(dataFile(initial.directory, 1, "full"), 400 * 16 * 2),
              "already queued columns drain after queue-full rejection");
    }

    // T1: only the exact pre-cutoff in-flight object may join the open tail.
    {
        auto& root = roots.emplace_back();FileSaver s0(0),s1(1);AcqConfig config;config.acqTimeNs=64;
        DataProcessor p0(0,nullptr,nullptr,config),p1(1,nullptr,nullptr,config);
        HostOutput output(32,50,{&p0,&p1},{&s0,&s1},nullptr,nullptr,8000,{},1.0,0,true);
        output.beginSession(6001);output.start();const auto gen=output.startSaving(root.path(),100,"tail");
        check(until([&]{return output.savingApplied(gen);}),"T1 configured");
        output.card(makeFrame(6001,0,10,1000000000LL,1));
        output.card(makeFrame(6001,1,10,1000000000LL,1));
        check(until([&]{return s0.acceptedCount()==1 && s1.acceptedCount()==1;}),"T1 initial files open");
        output.assemblyStarted(0,6001,11,1900000000LL,11);
        check(output.pollPhysicalRoundTimeout(2000000000LL),"T1 boundary");
        check(output.stageRoundPolicy({8,3,false,0,124,8,1}),"T1 latest Apply accepted while new round empty");
        auto wrong=std::const_pointer_cast<CardFrame>(makeFrame(6001,0,10,2010000000LL,3));wrong->firstIngressId=22;
        output.card(wrong);
        auto tail=std::const_pointer_cast<CardFrame>(makeFrame(6001,0,11,1900000000LL,2));tail->firstIngressId=11;tail->closed=2050000000LL;
        auto anotherCard=std::const_pointer_cast<CardFrame>(makeFrame(6001,1,11,2010000000LL,5));
        anotherCard->firstIngressId=23; // no old ingress token, completes before the eligible slow tail
        output.card(anotherCard);
        check(output.normalizerSnapshot().currentPhysicalDistinctCount==0,
              "T1 reverse arrival cannot consume the new K before the old token card closes");
        output.card(tail);
        output.sync(tail->trigger,{tail,anotherCard},false);
        const auto empty=output.normalizerSnapshot();
        check(empty.roundGeneration==1 && empty.currentPhysicalDistinctCount==0 &&
              empty.currentStartupFilteredCount==0 && empty.logicalDistinctAccepted==1 &&
              !empty.hasLastDistinctTrigger && empty.policy.revision==124,
              "T1 known pre-cutoff uncached tail cannot start the new round in card or sync");
        const auto firstNew=makeFrame(6001,0,20,2060000000LL,4);
        output.card(firstNew);output.sync(firstNew->trigger,{firstNew},false);
        const auto active=output.normalizerSnapshot();
        check(active.roundGeneration==1 && active.currentStartupFilteredCount==1 &&
              active.currentLogicalDistinctCount==0,"T1 first real new trigger consumes exactly one new K");
        check(until([&]{return s0.acceptedCount()>=3;}),"T1 exact tail written");
        const auto stopped=output.stopSaving();check(until([&]{return output.savingApplied(stopped);}),"T1 stopped");output.stop();
        for (const QString& lane : {QStringLiteral("A"),QStringLiteral("B")}) {
            QFile file(QDir(root.path()).filePath("Card1_Ch"+lane+"_tail_000.dat"));
            check(file.open(QIODevice::ReadOnly),"T1 old official lane");
            const QByteArray bytes=file.readAll();
            check(bytes.size()==64 && bytes.left(32)==QByteArray::fromHex(QByteArray("003c").repeated(16)) &&
                  bytes.mid(32)==QByteArray::fromHex(QByteArray("0040").repeated(16)),
                  "T1 exact old A/B sample bits include uncached slow tail");
        }
        check(hasSize(dataFile(root.path(),1,"tail"),32),"T1 other card sealed independently");
        check(hasSize(dataFile(QDir(root.path()).filePath("_late/session-6001-round-0"),1,"tail"),32),
              "T1 same trigger on another post-cutoff card remains isolated to the old round");
        check(hasSize(dataFile(QDir(root.path()).filePath("_late/session-6001-round-0"),0,"tail"),32),"T1 non-token isolated");
        check(!QFile::exists(QDir(root.path()).filePath("Card1_ChA_tail_001.dat")),"T1 no split official file");
    }
    // Before the idle watermark runs, post-cutoff x can itself be
    // the first card to finish an assembly already known on an old card.
    {
        auto& root = roots.emplace_back();FileSaver s0(0),s1(1);AcqConfig c;c.acqTimeNs=64;
        DataProcessor p0(0,nullptr,nullptr,c),p1(1,nullptr,nullptr,c);
        HostOutput out(32,50,{&p0,&p1},{&s0,&s1},nullptr,nullptr,8,{},1.0,0,true);
        out.beginSession(6010);out.start();
        const auto req=out.startSaving(root.path(),100,"classify-tail");
        check(until([&]{return out.savingApplied(req);}),"classify-tail writer");
        out.card(makeFrame(6010,0,9,1000000000,1));
        out.card(makeFrame(6010,1,9,1000000000,1));
        out.assemblyStarted(0,6010,12,1900000000,10);
        check(!out.stageRoundPolicy({4,1,false,0,16,4,1}),"stage while old active");
        const auto noToken=makeFrame(6010,1,10,2010000000,5);
        out.card(noToken);
        check(out.normalizerSnapshot().roundGeneration==0 &&
              out.normalizerSnapshot().logicalDistinctAccepted==1 &&
              out.normalizerSnapshot().lastDistinctTriggerTimeNs==1000000000,
              "pre-poll duplicate cannot create Timeout or refresh idle");
        out.card(makeFrame(6010,1,11,2020000000,4)); // genuinely new, discovers real Timeout
        const auto active=out.normalizerSnapshot();
        check(active.roundGeneration==1 && active.timeoutBoundaryResets==1 &&
              active.policy.revision==16 && active.currentPhysicalDistinctCount==1 &&
              active.currentStartupFilteredCount==1,"classify finds old idle then uses new K once");
        auto old=std::const_pointer_cast<CardFrame>(makeFrame(6010,0,10,1900000000,2));
        old->firstIngressId=12;old->closed=2050000000;
        out.card(old);out.sync(old->trigger,{old,noToken},false);
        check(out.normalizerSnapshot().currentPhysicalDistinctCount==1 &&
              out.normalizerSnapshot().lastDistinctTriggerTimeNs==2020000000,
              "old saved tail does not advance new round");
        const auto stop=out.stopSaving();
        check(until([&]{return out.savingApplied(stop);}),"classify-tail writer drained");
        out.stop();
        check(hasSize(dataFile(root.path(),0,"classify-tail"),64) &&
              hasSize(dataFile(root.path(),1,"classify-tail"),32) &&
              hasSize(dataFile(QDir(root.path()).filePath("_late/session-6010-round-0"),1,"classify-tail"),32),
              "classify old-tail official and quarantine remain separate");
    }
    // Exact deadline is the first instant of the new round for a new seq.
    // Include the current frame's assembly notification so self-matching at
    // the cutoff cannot silently consume its own new start.
    for(int delta : {-1,0,1}) {
        auto& root = roots.emplace_back();FileSaver s(0);AcqConfig c;c.acqTimeNs=64;
        DataProcessor p(0,nullptr,nullptr,c);
        HostOutput out(32,50,{&p},{&s},nullptr,nullptr,8,{},1.0,0,true);
        out.beginSession(6011);out.start();
        const auto req=out.startSaving(root.path(),100,"cutoff");
        check(until([&]{return out.savingApplied(req);}),"cutoff writer");
        out.card(makeFrame(6011,0,9,1000000000,1));
        check(!out.stageRoundPolicy({4,0,true,0,17,4,1}),"cutoff pending next policy");
        const auto at=2000000000LL+delta;
        auto frame=std::const_pointer_cast<CardFrame>(makeFrame(6011,0,10,at,2));
        frame->firstIngressId=13;
        out.assemblyStarted(0,6011,13,at,10);out.card(frame);out.sync(10,{frame},false);
        const auto after=out.normalizerSnapshot();
        check(after.roundGeneration==std::uint64_t(delta>=0) &&
              after.currentLogicalDistinctCount==std::uint64_t(delta<0?2:1),
              "T-1 old; T and T+1 recognize a true new first distinct");
        const auto stop=out.stopSaving();
        check(until([&]{return out.savingApplied(stop);}),"cutoff writer drained");
        out.stop();
        check(hasSize(dataFile(root.path(),0,"cutoff"),delta<0?64:32),
              "cutoff attribution agrees with old official columns");
        check(QFile::exists(QDir(root.path()).filePath("Card1_ChA_cutoff_001.dat"))==(delta>=0),
              "new deadline column persists under the new round only");
    }
    // Another card arrives late before Timeout; the actual pre-cutoff
    // packet then completes while the old round is still open. Check K
    // and old logical variants, with observable official vs late files.
    for (bool oldK : {false,true}) {
        auto& root = roots.emplace_back();FileSaver s0(0),s1(1);AcqConfig c;c.acqTimeNs=64;
        DataProcessor p0(0,nullptr,nullptr,c),p1(1,nullptr,nullptr,c);
        HostOutput out(32,50,{&p0,&p1},{&s0,&s1},nullptr,nullptr,8,{},1.0,oldK?3:0,true);
        out.beginSession(6012);out.start();
        const auto req=out.startSaving(root.path(),100,"before-timeout");
        check(until([&]{return out.savingApplied(req);}),"before-timeout writer");
        out.card(makeFrame(6012,0,9,1000000000,1));
        out.assemblyStarted(0,6012,12,1900000000,10);
        const auto late=makeFrame(6012,1,10,2010000000,5);
        out.card(late);
        auto soon=std::const_pointer_cast<CardFrame>(makeFrame(6012,0,10,1900000000,2));
        soon->firstIngressId=12;soon->closed=2020000000;
        out.card(soon);out.sync(10,{soon,late},false);
        const auto active=out.normalizerSnapshot();
        check(active.roundGeneration==0 && active.currentStartupFilteredCount==std::uint64_t(oldK?2:0) &&
              active.currentLogicalDistinctCount==std::uint64_t(oldK?0:2) && active.lastDistinctTriggerTimeNs==1900000000,
              "pre-Timeout late frame did not cache a fake logical decision; real old card consumes K/n");
        const auto stop=out.stopSaving();
        check(until([&]{return out.savingApplied(stop);}),"before-timeout writer drained");
        out.stop();
        if (oldK)
            check(s0.acceptedCount()==0 && s1.acceptedCount()==0 &&
                  !QFile::exists(dataFile(root.path(),0,"before-timeout")),
                  "neither unverified late K nor actual old control is written as a waveform");
        else
            check(hasSize(dataFile(root.path(),0,"before-timeout"),64) &&
                  !QFile::exists(dataFile(root.path(),1,"before-timeout")) &&
                  hasSize(dataFile(QDir(root.path()).filePath("_late/session-6012-round-0"),1,"before-timeout"),32),
                  "actual old logical column remains official, unindexed late column stays isolated");
    }
    // T1-K: an ingress token also owns an old identity when that card never
    // delivered an old logical column; writer eligibility stays separate.
    {
        auto& root = roots.emplace_back();
        FileSaver s0(0),s1(1);AcqConfig config;config.acqTimeNs=64;
        DataProcessor p0(0,nullptr,nullptr,config),p1(1,nullptr,nullptr,config);
        HostOutput out(32,50,{&p0,&p1},{&s0,&s1},nullptr,nullptr,8,{},1.0,3,true);
        out.beginSession(6009);out.start();
        const auto gen=out.startSaving(root.path(),100,"old-K");
        check(until([&]{return out.savingApplied(gen);}),"old-K configured");
        out.card(makeFrame(6009,0,10,1000000000,1)); // only K, no saved columns
        out.assemblyStarted(0,6009,12,1900000000,20);
        check(!out.stageRoundPolicy({8,0,true,0,15,8,1}),"old-K active");
        check(out.pollPhysicalRoundTimeout(2000000000),"true Timeout in K phase");
        auto old=std::const_pointer_cast<CardFrame>(makeFrame(6009,0,20,1900000000,2));
        old->firstIngressId=12;old->closed=2050000000;
        out.card(makeFrame(6009,1,10,2010000000,3)); // cached known earliest K
        out.card(makeFrame(6009,1,20,2020000000,4)); // only old ingress identity, K unfinished
        out.card(old);out.sync(old->trigger,{old},false);
        check(out.normalizerSnapshot().currentPhysicalDistinctCount==0 &&
              out.normalizerSnapshot().policy.revision==15,"old K-phase token does not use new K=0");
        const auto stop=out.stopSaving();
        check(until([&]{return out.savingApplied(stop);}),"old-K writer drained");
        out.stop();
        check(s0.acceptedCount()==0 && s1.acceptedCount()==0,
              "identity protection does not widen writer admission");
    }
    // T2: boundary triggered by a new frame still preserves an earlier
    // assembly for one card while the triggering frame reaches the new dir.
    {
        auto& root = roots.emplace_back();AutoSaveRoundCoordinator coordinator;coordinator.configure(root.path(),0);const auto initial=coordinator.beginSession(0);
        FileSaver s0(0),s1(1);s0.setSessionDirResolver([&](auto g){return coordinator.directoryFor(g);});s1.setSessionDirResolver([&](auto g){return coordinator.directoryFor(g);});
        AcqConfig config;config.acqTimeNs=64;DataProcessor p0(0,nullptr,nullptr,config),p1(1,nullptr,nullptr,config);
        AutoSaveRoundCoordinator::CommitResult next;
        HostOutput output(32,50,{&p0,&p1},{&s0,&s1},nullptr,nullptr,8000,[&](const PhysicalRoundEvent& e){if(e.kind==PhysicalRoundEvent::Kind::TimeoutBoundary)next=coordinator.commitBoundary(e.measurementSession,e.roundGeneration,AutoSaveBoundaryKind::Timeout,"tail-test");},1.0,0,true);
        output.setMeasurementSessionBinder([&](auto session){return coordinator.bindMeasurementSession(session).newSessionGen;});
        output.setSaveSessionResolver([&](auto session,auto round){return coordinator.resolveRound(session,round).sessionGen;});
        output.beginSession(6002);output.start();const auto configured=output.startSaving(initial.directory,100,"auto-tail");
        check(until([&]{return output.savingApplied(configured);}),"T2 configured");
        output.card(makeFrame(6002,0,10,1000000000LL,1));output.card(makeFrame(6002,1,10,1000000000LL,1));
        check(until([&]{return s0.acceptedCount()==1&&s1.acceptedCount()==1;}),"T2 old files open");
        output.assemblyStarted(0,6002,100,1900000000LL);
        output.assemblyStarted(1,6002,200,2010000000LL);
        auto nextFrame=std::const_pointer_cast<CardFrame>(makeFrame(6002,1,20,2010000000LL,2));nextFrame->firstIngressId=200;
        output.card(nextFrame);
        auto tail=std::const_pointer_cast<CardFrame>(makeFrame(6002,0,11,1900000000LL,3));tail->firstIngressId=100;tail->closed=2050000000LL;
        output.card(tail);
        check(until([&]{return s0.acceptedCount()>=2&&s1.acceptedCount()>=2;}),"T2 frames saved");
        const auto stopped=output.stopSaving();check(until([&]{return output.savingApplied(stopped);}),"T2 stop");output.stop();
        check(next.committed,"T2 boundary committed");
        check(hasSize(dataFile(initial.directory,0,"auto-tail"),64),"T2 eligible tail joined old file");
        check(hasSize(dataFile(next.directory,1,"auto-tail"),32),"T2 post-cutoff frame in new directory");
    }
    // T3: deadline closes the old file even if the exact assembly never
    // finishes in time; its eventual completed frame remains quarantined.
    {
        auto& root = roots.emplace_back();FileSaver saver(0);AcqConfig config;config.acqTimeNs=64;DataProcessor processor(0,nullptr,nullptr,config);
        HostOutput output(32,50,{&processor},{&saver},nullptr,nullptr,8000,{},1.0,0,true);
        output.beginSession(6003);output.start();const auto gen=output.startSaving(root.path(),100,"expired");
        check(until([&]{return output.savingApplied(gen);}),"T3 configured");
        output.card(makeFrame(6003,0,10,1000000000LL,1));check(until([&]{return saver.acceptedCount()==1;}),"T3 file opened");
        output.assemblyStarted(0,6003,30,1900000000LL);
        check(output.pollPhysicalRoundTimeout(2000000000LL),"T3 boundary");
        // The global queue can still be busy while this card has drained.
        // Its own watermark must seal the tail without a new round boundary.
        const std::vector<Time> cardWatermarks{2100000001LL};
        check(!output.pollPhysicalRoundTimeout(0,&cardWatermarks),"T3 card watermark seals without a new boundary");
        auto late=std::const_pointer_cast<CardFrame>(makeFrame(6003,0,11,1900000000LL,2));late->firstIngressId=30;late->closed=2200000000LL;output.card(late);
        check(until([&]{return saver.acceptedCount()>=2;}),"T3 late isolated");
        const auto stopped=output.stopSaving();check(until([&]{return output.savingApplied(stopped);}),"T3 stopped");output.stop();
        check(hasSize(dataFile(root.path(),0,"expired"),32),"T3 old file not reopened");
        check(hasSize(dataFile(QDir(root.path()).filePath("_late/session-6003-round-0"),0,"expired"),32),"T3 late exists separately");
    }
    // T4: a cached trigger after the idle deadline but before polling does
    // not reopen or append to the official old-round file.
    {
        auto& root = roots.emplace_back();FileSaver saver(0);AcqConfig config;config.acqTimeNs=64;DataProcessor processor(0,nullptr,nullptr,config);
        HostOutput output(32,50,{&processor},{&saver},nullptr,nullptr,8000,{},1.0,0,true);
        output.beginSession(6004);output.start();const auto gen=output.startSaving(root.path(),100,"cache");
        check(until([&]{return output.savingApplied(gen);}),"T4 configured");
        output.card(makeFrame(6004,0,10,1000000000LL,1));check(until([&]{return saver.acceptedCount()==1;}),"T4 file opened");
        output.card(makeFrame(6004,0,10,2010000000LL,2));
        check(until([&]{return saver.acceptedCount()>=2;}),"T4 cache hit isolated");
        const auto stopped=output.stopSaving();check(until([&]{return output.savingApplied(stopped);}),"T4 stopped");output.stop();
        check(hasSize(dataFile(root.path(),0,"cache"),32),"T4 old file unchanged");
        check(hasSize(dataFile(QDir(root.path()).filePath("_late/session-6004-round-0"),0,"cache"),32),"T4 late exists");
    }
    // A/B evidence: call the same source-side endSession fence as successful
    // STOP, without toggling saving. Check physical bytes BEFORE stopSaving.
    for (const int n : {0,3,15,16,17}) {
        auto& root = roots.emplace_back(); FileSaver saver(0); AcqConfig cfg; cfg.acqTimeNs=64;
        DataProcessor processor(0,nullptr,nullptr,cfg);
        std::atomic<int> ends{0};
        RawSaveReceipt receipts[2];
        HostOutput out(32,50,{&processor},{&saver},nullptr,nullptr,40,{},0,0);
        out.start();
        out.startSaving(root.path(),100,"stop",{},{},{},[&](const RawSaveReceipt& r){
            if (std::string(r.event)=="measurement" && ends<2) {
                receipts[ends.load()]=r;
                ++ends;
            }
        });
        out.beginSession(7000);
        for (int i=1;i<=n;++i) out.card(makeFrame(7000,0,i,i,i));
        out.endSession();
        check(until([&]{return ends==1;}),"STOP fenced receipt");
        check(saver.isSaving() && !saver.pairOpen() && receipts[0].totals.confirmed==unsigned(n)
              && receipts[0].totals.admitted==unsigned(n) && !receipts[0].totals.covered(),
              "STOP closes both files, partial/empty never certified");
        for(const auto channel : {"A","B"}) {
            QFile file(root.filePath(QString("Card1_Ch%1_stop_000.dat").arg(channel)));
            if (!n) { check(!file.exists(),"empty STOP creates no files"); continue; }
            check(file.open(QIODevice::ReadOnly) && file.size()==32*n,"STOP exact A/B length");
            const auto data=file.readAll();
            for (int i=1;i<=n && data.size()>=32*i;++i) {
                std::uint16_t actual=0;
                std::memcpy(&actual,data.constData()+(i-1)*32,2);
                int e=0; while ((2<<e)<=i) ++e;
                check(actual==((e+15)<<10)+((i-(1<<e))<<(10-e)),"STOP exact A/B trigger ID");
            }
        }
        out.beginSession(7001);
        out.card(makeFrame(7001,0,40,40,1));
        out.endSession(false);
        check(ends==1,"failed STOP no settlement");
        out.card(makeFrame(7001,0,41,41,2));
        out.observeSourceGap({Decision::StopTruncated,0,42,0,1,42,0});
        out.endSession();
        check(until([&]{return ends==2;}) && receipts[1].round.measurementSession==7001 &&
              receipts[1].capture!=receipts[0].capture && receipts[1].totals.confirmed==2 &&
              receipts[1].totals.truncated==1 && receipts[1].totals.interrupted==1 &&
              receipts[1].totals.gap(),"retry preserves old request, interruptions and capture identity");
        out.stop();
    }
    for (int after : {0,1}) {
        auto& root = roots.emplace_back(); FileSaver saver(0); AcqConfig cfg; cfg.acqTimeNs=64;
        DataProcessor processor(0,nullptr,nullptr,cfg);
        AutoSaveRoundCoordinator coord;
        bool active=false;
        HostOutput out(32,50,{&processor},{&saver},nullptr,nullptr,2,
            [&](const PhysicalRoundEvent& e){
                if(active && e.kind==PhysicalRoundEvent::Kind::CountBoundary)
                    coord.commitBoundary(e.measurementSession,e.roundGeneration,AutoSaveBoundaryKind::Count,"cut");
            },0,0);
        out.setSaveSessionResolver([&](auto s,auto r){return active ? coord.resolveRound(s,r).sessionGen : 0;});
        out.start(); out.beginSession(7100);
        out.card(makeFrame(7100,0,1,10,1));
        coord.configure(root.path(),0);
        const auto initial=coord.beginSession(0);
        if(after) out.card(makeFrame(7100,0,2,20,2));
        out.startSaving(initial.directory,100,"cut",coord.directoryResolver(),{},{},{},
            [&](const PhysicalRoundNormalizer::Snapshot& s){
                active=coord.bindMeasurementRound(s.measurementSession,s.roundGeneration).committed;
                return active;
            });
        if(!after) out.card(makeFrame(7100,0,2,20,2));
        out.card(makeFrame(7100,0,3,30,3)); out.card(makeFrame(7100,0,4,40,4));
        const auto target=coord.resolveRound(7100,1);
        const auto stale=coord.bindMeasurementRound(7100,0);
        check(stale.failed && !coord.faulted() && coord.resolveRound(7100,1).sessionGen==target.sessionGen,
              "active retry preserves newer binding");
        out.endSession(); out.stop();
        for(const auto channel: {"A","B"}) {
            QFile file(QDir(coord.directoryFor(target.sessionGen)).filePath(
                QString("Card1_Ch%1_cut_000.dat").arg(channel)));
            check(file.open(QIODevice::ReadOnly) && file.size()==64,"cutover R+1 pair length");
            if(file.size()==64) {
                const auto bytes=file.readAll(); std::uint16_t a=0,b=0;
                std::memcpy(&a,bytes.constData(),2); std::memcpy(&b,bytes.constData()+32,2);
                check(a==0x4200 && b==0x4400,"cutover R+1 ordered IDs");
            }
        }
    }
    // The fast card crosses Count before its last frame enters the FIFO.
    // Card 2 can lag across a real 50 ms writer-idle cycle, or past the
    // source watermark. No GUI, stopSaving or next-round trigger is needed.
    for (bool expired : {false,true}) {
        auto& root = roots.emplace_back(); FileSaver a(0),b(1); AcqConfig cfg; cfg.acqTimeNs=64;
        DataProcessor pa(0,nullptr,nullptr,cfg),pb(1,nullptr,nullptr,cfg);
        RawSaveTotals summary[2];
        std::string fragment;
        std::atomic<int> closed{0};
        HostOutput out(32,50,{&pa,&pb},{&a,&b},nullptr,nullptr,3,{},0,0);
        out.start(); out.beginSession(7150);
        out.startSaving(root.path(),100,"fence",{},{},{},[&](const RawSaveReceipt& r) {
            if(std::string(r.event)=="measurement") summary[r.card]=r.totals;
            if(std::string(r.event)=="fragment") fragment=r.firstFragment;
            if(std::string(r.event)=="round") ++closed;
        });
        for(int j=1;j<=2;++j) for(int card=0;card<2;++card)
            out.card(makeFrame(7150,card,j,j,j));
        out.card(makeFrame(7150,0,3,3,3));
        check(until([&] {return closed.load()==1 && b.acceptedCount()==2;}),
              "fast card fenced only after final data; slow card still pending");
        std::this_thread::sleep_for(65ms);
        const Time now=expired ? 110000003 : 65000003;
        const std::vector<Time> watermarks{now,now};
        out.pollPhysicalRoundTimeout(0,&watermarks,now);
        if(expired) check(until([&] {return closed.load()==2;}),"late limit sealed card");
        else check(closed.load()==1,"writer-idle did not prematurely close a slow card");
        out.card(makeFrame(7150,1,3,now,3));
        out.endSession();out.stop();
        check(summary[0].covered() && summary[0].confirmed==3 && summary[1].confirmed==3 &&
              summary[1].covered()==!expired && summary[1].fragments==unsigned(expired),
              "both cards reconcile official vs late files");
        for(int card=0;card<2;++card) for(const auto side:{"A","B"}) {
            const QString name=QString("Card%1_Ch%2_fence_000.dat").arg(card+1).arg(side);
            QFile main(root.filePath(name));
            const bool late=expired && card==1;
            check(main.open(QIODevice::ReadOnly) && main.size()==(late?64:96),"official pair length");
            const auto data=main.readAll();
            for(int i=0; i<3 && data.size()>=32*(i+1); ++i) {
                const std::uint16_t ids[]={0x3c00,0x4000,0x4200};
                std::uint16_t actual=0;std::memcpy(&actual,data.constData()+32*i,2);
                check(actual==ids[i],"official paired trigger order");
            }
            const auto path=root.filePath("_late/session-7150-round-0/"+name);
            if(late) {
                check(allHalfValues(path,0x4200,16),"only delayed ID in late pair");
                if(QString::fromLatin1(side)=="A")
                    check(QFileInfo(QString::fromStdString(fragment))==QFileInfo(path),
                          "receipt names the actual retained fragment");
            } else check(!QFile::exists(path),"normal Count produced no extra fragment");
        }
    }
    // A healthy writer must remain writable after a single full queue.
    {
        auto& root = roots.emplace_back(); FileSaver a(0),b(1); AcqConfig cfg; cfg.acqTimeNs=64;
        DataProcessor pa(0,nullptr,nullptr,cfg),pb(1,nullptr,nullptr,cfg);
        std::atomic<bool> held{false},release{false},alert{false};
        RawSaveTotals summary;
        a.setOpenRaceForTest([&](auto,auto){held=true;until([&]{return release.load();});});
        HostOutput out(32,50,{&pa,&pb},{&a,&b},nullptr,nullptr,500,{},0,0);
        out.start();out.beginSession(7200);
        out.startSaving(root.path(),500,"loss",{},{},{},[&](const RawSaveReceipt& r){
            if (r.card==1 && std::string(r.event)=="queue_full") alert=true;
            if (r.card==1 && std::string(r.event)=="measurement") summary=r.totals;
        });
        out.card(makeFrame(7200,0,1,1,1));
        check(until([&]{return held.load();}),"writer held");
        for(int i=1;i<=401;++i) out.card(makeFrame(7200,1,i,i,1));
        check(alert && out.stats().saveQueueFull==1,"401st alerts before drain");
        release=true;
        check(until([&]{return b.acceptedCount()==400;}),"400 preserved");
        out.card(makeFrame(7200,1,402,402,2));
        out.endSession();out.stop();
        check(summary.gap() && !summary.ioFault && summary.queueFull==1 &&
              summary.admitted==401 && summary.confirmed==401 && a.savedCount()==1,
              "queue loss sticky, recovered writes and other card preserved");
    }
    // STOP failure keeps the same frontend/session. Successful local STOP
    // neither waits for this slow writer nor lets stale idle synthesize a
    // boundary. Replayed new-session bytes must not leak into the old pair.
    {
        auto& root = roots.emplace_back(); FileSaver saver(0); AcqConfig cfg; cfg.acqTimeNs=64;
        DataProcessor p(0,nullptr,nullptr,cfg);
        std::atomic<bool> held{false}, release{false};
        std::atomic<int> ends{0};
        RawSaveReceipt receipt;
        std::vector<std::uint64_t> frontend;
        int timeouts=0;
        saver.setOpenRaceForTest([&](auto,auto){if(!held.exchange(true)) until([&]{return release.load();});});
        HostOutput out(32,50,{&p},{&saver},nullptr,nullptr,20,[&](const PhysicalRoundEvent& e){
            if(e.kind==PhysicalRoundEvent::Kind::TimeoutBoundary) ++timeouts;
        },0.05,0,true);
        out.setFrontendSessionSink([&](auto session){frontend.push_back(session);});
        out.start();
        const auto started=out.startSaving(root.path(),50,"stop-slow",{},{},{},[&](const RawSaveReceipt& r){
            if (std::string(r.event)!="measurement") return;
            if (r.round.measurementSession==8800) receipt=r;
            ++ends;
        });
        check(until([&]{return out.savingApplied(started);}),"slow STOP writer configured");
        out.beginSession(8800);
        out.card(makeFrame(8800,0,1,1000000000,1));
        check(until([&]{return held.load();}),"slow STOP writer latched");
        out.endSession(false);
        check(frontend==std::vector<std::uint64_t>{8800} && ends==0 &&
              out.normalizerSnapshot().measurementSession==8800,
              "failed STOP preserves frontend and does not seal the writer");
        out.card(makeFrame(8800,0,2,1010000000,2));
        out.card(makeFrame(8800,0,3,1020000000,3));
        out.endSession();
        check(ends==0 && frontend==std::vector<std::uint64_t>{8800,0} &&
              !out.pollPhysicalRoundTimeout(1200000000) && timeouts==0,
              "raw input fence returns before disk and no post-fence Timeout");
        out.beginSession(8801);
        out.card(makeFrame(8801,0,1,1300000000,4));
        release=true;
        out.endSession();
        check(until([&]{return ends==2;}),"slow STOP both session receipts settle");
        check(receipt.round.measurementSession==8800 && receipt.totals.admitted==3 &&
              receipt.totals.confirmed==3 && receipt.totals.interrupted==1 &&
              receipt.totals.gap() && saver.isSaving(),"live writer reports failed STOP separately from successful pairs");
        for (const auto lane : {"A","B"}) {
            QFile old(root.filePath(QString("Card1_Ch%1_stop-slow_000.dat").arg(lane)));
            check(old.open(QIODevice::ReadOnly),"old slow STOP lane exists");
            const auto expected=std::array<unsigned char,3>{0x3c,0x40,0x42};
            const auto bytes=old.readAll();
            check(bytes.size()==96,"old slow STOP lane contains 3 whole columns");
            for(int v=0;v<3;++v) for(int i=0;i<16 && bytes.size()==96;++i)
                check(bytes.at((v*16+i)*2)==0 && static_cast<unsigned char>(bytes.at((v*16+i)*2+1))==expected[v],
                      "slow writer retains exact pre-fence trigger order");
            check(allHalfValues(root.filePath(QString("Card1_Ch%1_stop-slow_001.dat").arg(lane)),0x4400,16),
                  "quick restart lane belongs only to the new session");
        }
        out.stop();
    }
    // Finish asynchronous journals while Qt logging is still alive. Waiting
    // from a static destructor can deadlock against Qt process teardown.
    check(scan::drain(15000), "all scan reports drained before Qt teardown");
    check(until([] { return scan::finishReports(); }), "scan report worker exited");
    if (g_failures == 0) {
        std::cout << "count_boundary_save_binding_test: C1-C10 ALL PASS\n";
        return 0;
    }
    std::cout << "count_boundary_save_binding_test: " << g_failures
              << " FAILURE(S)\n";
    return 1;
}

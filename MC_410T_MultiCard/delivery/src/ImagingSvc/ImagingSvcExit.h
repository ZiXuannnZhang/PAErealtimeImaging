#pragma once
#include "ImagingSvc.h"
#include <QCoreApplication>
#include <thread>
#include <chrono>
#include <cstdlib>

// Install only in a standalone child. The integration-test child exercises
// the same exit contract after a real SHM ACK with the error datagram dropped.
inline void installImagingSvcFatalExit(ImagingSvc& svc, QCoreApplication& app)
{
    QObject::connect(&svc,&ImagingSvc::fatalStopRequested,&app,[] {
        // Only this dedicated, failed GPU child may terminate itself. Raw
        // saving and video live in the parent. Bound cleanup even when an
        // external CUDA destructor hangs and the error datagram was lost.
        try {
            std::thread([] {
                std::this_thread::sleep_for(std::chrono::seconds(2));
                std::_Exit(73);
            }).detach();
        } catch (...) { std::_Exit(73); }
        QCoreApplication::exit(73);
    });
}

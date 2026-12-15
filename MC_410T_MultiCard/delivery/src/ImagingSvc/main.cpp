#include <QCoreApplication>
#include <QFile>
#include <QDir>
#include "ImagingSvc.h"
#include "ProcessScheduling.h"
#include <thread>
#include <chrono>
#include <cstdlib>

// =====================================================================
// ImagingSvc 子进程入口
// 启动后通过 ZMQ 等待主进程下发配置和脉冲数据，
// 调用 GPU 进行光声图像重建，并将结果写回共享内存。
//
// 对应《成像功能扩展设计方案》v2.0 §3.4
// =====================================================================
int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    app.setApplicationName("ImagingSvc");

    const auto scheduling = ProcessScheduling::applyIngressProtectionScheduling();
    qInfo().noquote() << scheduling.logLine;

    ImagingSvc svc;
    if (!svc.initialize()) {
        qCritical() << "ImagingSvc: Initialization failed, exiting";
        return 1;
    }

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
    return app.exec();
}

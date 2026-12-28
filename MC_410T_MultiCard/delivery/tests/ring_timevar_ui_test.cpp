#include "RingConfigDialog.h"
#include "ImagingController.h"
#include "RingTimevarLowpassSettings.h"
#include "RoundPolicySettings.h"
#include "PaimageAcquisition/SettingsPath.h"
#include <QApplication>
#include <QCheckBox>
#include <QPushButton>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QTimer>
#include <QMessageBox>
#include <QTabWidget>
#include <QFile>
#include <QFontDatabase>
#include <QGroupBox>
#include <QLineEdit>
#include <QLabel>
#include <iostream>
#include <stdexcept>

void check(bool b,const char* msg){if(!b)throw std::runtime_error(msg);}
template<class T>T* widget(QObject& d,const char* name){auto *w=d.findChild<T*>(name);check(w,name);return w;}
void click(RingConfigDialog& d,const QString& name) {
    for(auto* b:d.findChildren<QPushButton*>())if(b->text()==name){b->click();return;}
    throw std::runtime_error("button not found");
}
void dismissMessage(){QTimer::singleShot(10,[]{for(auto* w:QApplication::topLevelWidgets())if(auto* box=qobject_cast<QMessageBox*>(w))box->accept();});}

void checkVideoSettings(RingConfigDialog& dialog, ImagingController& controller)
{
    auto* enabled = widget<QCheckBox>(dialog, "ringVideoEnabled");
    auto* resolution = widget<QComboBox>(dialog, "ringVideoResolution");
    auto* fps = widget<QComboBox>(dialog, "ringVideoFps");
    check(!enabled->isChecked() && !resolution->isEnabled() && !fps->isEnabled(), "recording factory enable state");
    check(resolution->count() == 5 && resolution->currentIndex() == 2 &&
          resolution->currentText() == QStringLiteral("1280×1280"), "recording factory resolution");
    check(fps->count() == 3 && fps->currentIndex() == 1 && fps->currentText() == "30 fps", "recording factory fps");
    for (int index = 0; index < resolution->count(); ++index)
        check(resolution->itemData(index).toInt() == RingVideoConfig::resolutions[index], "resolution option");
    for (int index = 0; index < fps->count(); ++index)
        check(fps->itemData(index).toInt() == RingVideoConfig::frameRates[index], "fps option");
    check(enabled->parentWidget() == resolution->parentWidget() && enabled->parentWidget() == fps->parentWidget(),
          "recording controls are not on one row");

    enabled->setChecked(true);
    check(resolution->isEnabled() && fps->isEnabled(), "recording controls stayed disabled");
    resolution->setCurrentIndex(4);
    fps->setCurrentIndex(2);
    enabled->setChecked(false);
    check(!resolution->isEnabled() && !fps->isEnabled() && resolution->currentIndex() == 4 &&
          fps->currentIndex() == 2, "disabled recording dropped the selected values");
    click(dialog, "设为默认");
    check(RingConfigDialog::loadVideoRecordDefaults() == RingVideoConfig{false, 1920, 60},
          "disabled preferences did not persist");
    enabled->setChecked(true);
    click(dialog, "设为默认");
    check(RingConfigDialog::loadVideoRecordDefaults() == RingVideoConfig{true, 1920, 60}, "startup defaults differ");
    {
        RingConfigDialog reopened(&controller);
        check(widget<QCheckBox>(reopened, "ringVideoEnabled")->isChecked() &&
              widget<QComboBox>(reopened, "ringVideoResolution")->currentData().toInt() == 1920 &&
              widget<QComboBox>(reopened, "ringVideoFps")->currentData().toInt() == 60, "new dialog lost video defaults");
    }

    int applications = 0;
    RingVideoConfig received;
    const auto videoConnection = QObject::connect(&dialog, &RingConfigDialog::videoRecordConfigChanged,
        [&](const RingVideoConfig& config) { ++applications; received = config; });
    const auto lifecycle = controller.serviceLifecycleToken();
    const auto scanSize = controller.ringConfig().alinesPerFrame;
    click(dialog, "应用");
    check(applications == 1 && received == RingVideoConfig{true, 1920, 60} &&
          controller.ringConfig().alinesPerFrame == scanSize &&
          controller.serviceLifecycleToken() == lifecycle, "video-only apply touched measurement configuration");
    resolution->setCurrentIndex(0);
    fps->setCurrentIndex(0);
    enabled->setChecked(false);
    dialog.reject();
    check(enabled->isChecked() && resolution->currentIndex() == 4 && fps->currentIndex() == 2 &&
          applications == 1, "cancel changed accepted video config");
    resolution->setCurrentIndex(0);
    click(dialog, "恢复默认");
    check(resolution->currentIndex() == 4 && fps->currentIndex() == 2, "restore video defaults");
    fps->setCurrentIndex(0);
    click(dialog, "确定");
    check(applications == 2 && received == RingVideoConfig{true, 1920, 24} &&
          controller.serviceLifecycleToken() == lifecycle, "video-only OK changed measurement");
    QObject::disconnect(videoConnection);

    QSettings ini(paimageSettingsPath(), QSettings::IniFormat);
    ini.beginGroup("RingConfigDialog/Defaults");
    ini.setValue("ringVideoResolution", "broken");
    ini.setValue("ringVideoFps", 25);
    ini.sync();
    check(RingConfigDialog::loadVideoRecordDefaults() == RingVideoConfig{true, 1280, 30}, "invalid video INI fallback");
    for (const auto* key : {"ringVideoEnabled", "ringVideoResolution", "ringVideoFps"}) ini.remove(key);
    ini.sync();
    std::cout << "PASS video UI 5x3 defaults, disable retains values, INI restart/restore/fallback, apply/OK/cancel\n";
}

int main(int argc,char** argv) {
    QApplication app(argc,argv);
    QFontDatabase::addApplicationFont("C:/Windows/Fonts/msyh.ttc");
    app.setFont(QFont("Microsoft YaHei",9));
    try {
        // Dedicated executable directory: never shares the production INI path.
        check(QCoreApplication::applicationDirPath().endsWith("ui-isolated"),"unsafe settings path");
        QFile::remove(paimageSettingsPath());
        {
            QSettings ini(paimageSettingsPath(),QSettings::IniFormat);
            const auto group = RoundPolicySettings::groupName()+"/";
            ini.setValue(group+"maskLen",300);
            ini.sync();
            QString error;
            check(!RoundPolicySettings::loadRingPlan(&error).hasGeometry() && error.isEmpty(),"unset geometry");
            ImagingController ctrl;
            RingConfigDialog d(&ctrl);
            d.setAcquisitionParams(4,4000);
            auto *o=widget<QSpinBox>(d,"ringScanOverlapAlines"), *t=widget<QSpinBox>(d,"ringTotalAlines");
            auto *l=widget<QSpinBox>(d,"ringDbrMaskLen");
            check(!o->value() && o->singleStep()==16 && l->value()==20,"legacy absolute mask ignored");
            o->stepUp();
            auto *ch=widget<QCheckBox>(d,"ringChannel7");
            ch->setChecked(false);
            check(o->value()==16 && o->singleStep()==14 && !d.applyConfig(&error) &&
                  error.contains("重叠"),"channel change must revalidate without rewriting overlap");
            dismissMessage();click(d,"设为默认");ini.sync();
            check(!ini.contains(group+"scanOverlapAlines"),"invalid overlap saved");
            ch->setChecked(true);
            l->setValue(630);
            check(!d.applyConfig(&error) && error.contains("波长2") && error.contains("全零"),"b+L=D accepted");
            l->setValue(21);
            check(d.applyConfig(&error) && ctrl.ringScanOverlapAlines()==16,"valid overlap");
            click(d,"设为默认");ini.sync();
            RingConfigDialog restart(&ctrl);
            check(!ini.contains(group+"maskLen") && ini.value(group+"dbrMaskRelLen").toInt()==21 &&
                  widget<QSpinBox>(restart,"ringDbrMaskLen")->value()==21 &&
                  widget<QSpinBox>(restart,"ringScanOverlapAlines")->value()==16 &&
                  RoundPolicySettings::loadRingPlan().logicalTriggers==1002,"relative INI restart");
            AcquisitionRoundPlan raw;
            QObject::connect(&d,&RingConfigDialog::acquisitionRoundsApplied,[&](auto p){raw=p;});
            t->setValue(7984);o->setValue(32);
            check(!d.applyConfig(&error) && raw.totalAlines==8016 && raw.overlapAlines==32 &&
                  raw.logicalTriggers==1002 && d.hasPendingMeasurementConfig(),"raw-only same P");
            t->setValue(6000);o->setValue(48);d.reject();
            frontend_filter::Config filter;
            check(t->value()==7984 && o->value()==32 && d.prepareImaging(4,filter,&error) &&
                  ctrl.ringScanOverlapAlines()==16 && ctrl.ringConfig().alinesPerFrame==8000 &&
                  d.hasPendingMeasurementConfig(),"cancel T/O or stale window promotion");
            for (int bad : {-16,1,INT_MAX}) {
                ini.setValue(group+"scanOverlapAlines",bad);ini.sync();
                check(!RoundPolicySettings::loadRingPlan(&error).hasGeometry() && error.contains("重叠"),"bad cold INI");
            }
            RingConfigDialog invalid(&ctrl);
            invalid.setAcquisitionParams(4,4000);
            check(!invalid.prepareImaging(4,filter,&error) && invalid.hasPendingMeasurementConfig(),
                  "invalid stored overlap must not become an accepted clamped draft");
            check(!AcquisitionRoundPlan::ring(INT_MAX-1,1,0,false,0,2).hasGeometry(),"wide overflow");
            ini.clear();ini.sync();
            std::cout<<"PASS O/L migration, dynamic step, all-zero, raw-only rollback, same P old window, bad INI"<<std::endl;
        }
        {QSettings old(paimageSettingsPath(),QSettings::IniFormat);
            old.setValue("RingConfigDialog/Defaults/apod",2);
            old.setValue("RingConfigDialog/Defaults/distWeight",8);
            old.setValue("RingConfigDialog/Defaults/minDistMm",9);
            old.setValue("RingConfigDialog/Defaults/filteredDasEnabled",true);
            old.setValue("RingConfigDialog/Defaults/filteredDasOrder","broken");}
        ImagingController controller;
        RingConfigDialog dlg(&controller);dlg.setAcquisitionParams(4,20000);
        check(!dlg.timevarConfig().enabled,"factory enabled");
        check(!dlg.fbpSettings().enabled,"legacy settings changed algorithm selection");
        check(!dlg.findChild<QObject*>("filteredDasEnabled"),"retired filter widget survived");
        for(auto* label:dlg.findChildren<QLabel*>())check(!label->text().contains("Apodization")&&
            !label->text().contains("距离权重指数")&&!label->text().contains("MinDistance"),"retired DAS control survived");
        check(!widget<QSpinBox>(dlg,"timevarP1")->isEnabled(),"OFF controls enabled");
        for(auto* w:dlg.findChildren<QCheckBox*>())check(!w->text().contains("补偿")&&!w->text().contains("Plot"),"old controls");
        auto advanced=[&](bool accept,bool invalid=false) {
            QTimer::singleShot(0,[&,accept,invalid] {
                auto* d=dlg.findChild<QDialog*>("timevarAdvancedDialog");check(d,"advanced dialog");
                widget<QSpinBox>(*d,"timevarWindowLength")->setValue(129);
                widget<QDoubleSpinBox>(*d,"timevarOverlapRatio")->setValue(.625);
                widget<QCheckBox>(*d,"timevarFftAuto")->setChecked(false);
                widget<QSpinBox>(*d,"timevarFftLength")->setValue(invalid?128:192);
                widget<QDoubleSpinBox>(*d,"timevarFilterOrder")->setValue(2.5);
                widget<QComboBox>(*d,"timevarTransition")->setCurrentText("linear");
                auto* buttons=d->findChild<QDialogButtonBox*>();
                if(invalid) {
                    dismissMessage();
                    QTimer::singleShot(10,d,&QDialog::reject);
                }
                buttons->button(accept?QDialogButtonBox::Ok:QDialogButtonBox::Cancel)->click();
            });
            widget<QPushButton>(dlg,"timevarAdvanced")->click();
        };
        advanced(false);check(dlg.timevarConfig().windowLength==128,"advanced cancel changed draft");
        advanced(true,true);check(dlg.timevarConfig().windowLength==128,"invalid advanced accepted");
        advanced(true);check(dlg.timevarConfig().fftLength==192,"advanced OK missing");
        check(controller.ringTimevarConfig().fftLength==0,"advanced prematurely applied");
        dlg.reject();check(dlg.timevarConfig().fftLength==0,"parent cancel retained draft");
        advanced(true);widget<QCheckBox>(dlg,"timevarEnabled")->setChecked(true);
        widget<QDoubleSpinBox>(dlg,"timevarFcMaxMhz")->setValue(42);
        widget<QDoubleSpinBox>(dlg,"timevarFcMinMhz")->setValue(2);
        widget<QSpinBox>(dlg,"timevarP1")->setValue(700);widget<QSpinBox>(dlg,"timevarP2")->setValue(2100);
        check(dlg.applyConfig(),"apply rejected");const auto accepted=dlg.timevarConfig();
        check(ring_timevar::toJson(accepted)==ring_timevar::toJson(controller.ringTimevarConfig()),"controller snapshot differs");
        widget<QSpinBox>(dlg,"timevarP2")->setValue(2200);dlg.reject();
        check(dlg.timevarConfig().p2==2100,"cancel lost applied snapshot");
        QSettings ini(paimageSettingsPath(),QSettings::IniFormat);ini.setValue("RingConfigDialog/Defaults/enhanceFreq",true);ini.sync();
        click(dlg,"设为默认");ini.sync();
        for(const auto* key:{"apod","distWeight","minDistMm","filteredDasEnabled","filteredDasOrder"})
            check(!ini.contains(QString("RingConfigDialog/Defaults/")+key),"retired settings persisted");
        RingConfigDialog restarted(&controller);restarted.setAcquisitionParams(4,20000);
        check(ring_timevar::toJson(restarted.timevarConfig())==ring_timevar::toJson(accepted),"startup lost defaults");
        widget<QSpinBox>(restarted,"timevarP2")->setValue(2300);click(restarted,"恢复默认");
        check(restarted.timevarConfig().p2==2100,"restore defaults differs");
        check(restarted.applyConfig(),"first imaging config rejected");
        checkVideoSettings(restarted, controller);
        ini.sync();check(!ini.contains("RingConfigDialog/Defaults/enhanceFreq"),"legacy key not cleaned");
        widget<QSpinBox>(restarted,"timevarP2")->setValue(6000);dismissMessage();click(restarted,"设为默认");
        ini.sync();check(ini.value("RingConfigDialog/Defaults/timevarLpP2").toInt()==2100,"invalid draft saved");
        dismissMessage();check(!restarted.applyConfig(),"invalid config applied");
        check(controller.ringTimevarConfig().p2==2100,"invalid partially applied");
        restarted.reject();restarted.show();restarted.findChild<QTabWidget*>()->setCurrentIndex(1);app.processEvents();
        restarted.grab().save(QCoreApplication::applicationDirPath()+"/ring-timevar-ui.png");
        widget<QCheckBox>(restarted,"timevarEnabled")->parentWidget()->grab().save(
            QCoreApplication::applicationDirPath()+"/ring-timevar-controls.png");
        // A bad saved snapshot falls back atomically and is never overwritten on load.
        ini.setValue("RingConfigDialog/Defaults/timevarLpP2","broken");ini.sync();
        dismissMessage();
        RingConfigDialog badDefaults(&controller);app.processEvents();
        check(!badDefaults.timevarConfig().enabled&&badDefaults.timevarConfig().p2==2000,
              "bad saved snapshot partly enabled");
        ini.sync();check(ini.value("RingConfigDialog/Defaults/timevarLpP2").toString()=="broken",
                         "load rewrote bad defaults");
        ini.beginGroup("RingConfigDialog/Defaults");auto deep=accepted;deep.p2=5000;
        ring_timevar::saveSettings(ini,deep);ini.endGroup();ini.sync();
        RingConfigDialog deepDefaults(&controller);deepDefaults.setAcquisitionParams(4,30000);
        check(deepDefaults.timevarConfig().enabled&&deepDefaults.timevarConfig().p2==5000,
              "lazy UI validated saved defaults against placeholder depth");
        check(deepDefaults.applyConfig(),"deep startup config failed");
        deepDefaults.setAcquisitionParams(4,16000);dismissMessage();
        check(!deepDefaults.applyConfig()&&deepDefaults.timevarConfig().p2==5000,
              "depth change silently clamped configuration");
        QFile::remove(paimageSettingsPath());
        RingConfigDialog fbp(&controller);fbp.setAcquisitionParams(4,4000);
        widget<QComboBox>(fbp,"ringReconAlgorithm")->setCurrentIndex(1);
        check(fbp.fbpSettings().enabled,"FBP selector isolation");
        check(fbp.applyConfig(),"FBP apply failed");
        widget<QComboBox>(fbp,"ringReconAlgorithm")->setCurrentIndex(0);fbp.reject();
        check(fbp.fbpSettings().enabled,"cancel lost accepted FBP algorithm");
        widget<QLineEdit>(fbp,"fbpDensities")->setText("broken");QString err;
        check(!fbp.applyConfig(&err),"invalid density applied");
        fbp.reject();check(fbp.fbpSettings().densities[0]==1000,"cancel retained invalid density");
        click(fbp,"设为默认");RingConfigDialog fbpRestart(&controller);fbpRestart.setAcquisitionParams(4,4000);
        check(fbpRestart.fbpSettings().enabled,"restart lost FBP algorithm");
        fbpRestart.show();fbpRestart.findChild<QTabWidget*>()->setCurrentIndex(1);app.processEvents();
        fbpRestart.grab().save(QCoreApplication::applicationDirPath()+"/ring-fbp-ui.png");

        check(!fbpRestart.findChild<QPushButton*>("ringConfirmAcquisitionPlan"),
              "imaging dialog has no raw acquisition confirmation control");
        const auto initialTotal = controller.ringConfig().alinesPerFrame;
        widget<QSpinBox>(fbpRestart, "ringTotalAlines")->setValue(initialTotal * 2);
        check(fbpRestart.applyConfig(&err), "apply changed imaging geometry");
        frontend_filter::Config filter;
        check(fbpRestart.prepareImaging(4,filter,&err) &&
              controller.ringConfig().alinesPerFrame == initialTotal * 2,
              "imaging geometry is independent of an acquisition preset");
        click(fbpRestart, QStringLiteral("设为默认"));
        check(RoundPolicySettings::loadRingPlan().totalAlines == initialTotal*2,
              "settings save without an acquisition confirmation");
        QFile::remove(paimageSettingsPath());
        std::cout<<"PASS UI advanced/parent cancel, apply, defaults, restart, invalid draft isolation\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}

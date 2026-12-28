#pragma once
#include <QCoreApplication>
#include <QString>
#include <QSettings>
#include <QFileInfo>
#include <QFile>
#include <QDateTime>
inline QString paimageSettingsPath(){return QCoreApplication::applicationDirPath()+QStringLiteral("/PAimageReceiverDiagnostics.ini");}
inline bool createdPortableSettings = false;
inline bool seedPaimageSettingsFrom(const QSettings &source){
    if(QFileInfo::exists(paimageSettingsPath()))return false;
    createdPortableSettings = true;
    // Read the existing application's parameters once; all setters target only
    // this independent INI. The legacy registry namespace is never written.
    QSettings target(paimageSettingsPath(),QSettings::IniFormat);
    for(const auto& key:source.allKeys())target.setValue(key,source.value(key));
    target.setValue("Migration/Source","HKCU/Software/MC410T/MC410T_Receiver (read only)");
    target.setValue("Migration/CopiedAt",QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
    target.sync();return target.status()==QSettings::NoError;
}

inline bool seedPaimageSettingsFromResource(const QString &resourcePath = QStringLiteral(":/resources/default_settings.ini")){
    if(QFileInfo::exists(paimageSettingsPath()))return false;
    QFile src(resourcePath);
    if(!src.open(QIODevice::ReadOnly))return false;
    const QByteArray data = src.readAll();
    QFile dst(paimageSettingsPath());
    if(!dst.open(QIODevice::WriteOnly | QIODevice::Truncate))return false;
    if(dst.write(data) != data.size() || !dst.flush()){dst.close();QFile::remove(paimageSettingsPath());return false;}
    dst.close();
    createdPortableSettings = true;
    return true;
}

inline bool seedPaimageSettings(){
    if(QFileInfo::exists(paimageSettingsPath()))return false;
    if(seedPaimageSettingsFromResource())return true;
    QSettings source("MC410T","MC410T_Receiver");
    return seedPaimageSettingsFrom(source);
}

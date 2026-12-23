#pragma once
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <memory>
#include <QStandardPaths>
#include <QUuid>
#include <qt_windows.h>
#include "ScanTarget.h"

namespace paimage::scan {
inline QString uuid() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
inline QString hash(const QByteArray& b) {
    return QString::fromLatin1(QCryptographicHash::hash(b,QCryptographicHash::Sha256).toHex());
}
struct Handle {
    HANDLE h;
    ~Handle() { if (h!=INVALID_HANDLE_VALUE) CloseHandle(h); }
    QString resolved() const {
        std::wstring path(32768,L'\0');
        const auto n=GetFinalPathNameByHandleW(h,path.data(),DWORD(path.size()),FILE_NAME_NORMALIZED);
        if (!n || n>=path.size()) return {};
        return QString::fromWCharArray(path.data(),int(n));
    }
    QString id() const {
        BY_HANDLE_FILE_INFORMATION i{};
        if (!GetFileInformationByHandle(h,&i)) return {};
        return QString("%1-%2-%3-%4-%5").arg(i.dwVolumeSerialNumber).arg(i.nFileIndexHigh)
            .arg(i.nFileIndexLow).arg(i.ftCreationTime.dwHighDateTime).arg(i.ftCreationTime.dwLowDateTime);
    }
};
inline HANDLE directory(const QString& path) {
    return CreateFileW(path.toStdWString().c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,
        nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,nullptr);
}
inline QString dirId(const QString& path) { return Handle{directory(path)}.id(); }

inline Target target(QString dir,quint64 gen=0) {
    if (dir.isEmpty()) return {};
    dir=QDir(dir).absolutePath();
    return {dir,dirId(dir),gen};
}

// One durable intent per physical file. Record revisions are independent of file sequence.
class Journal {
    QString root;
    QMap<QString,QJsonObject> files;
    QMap<QString,std::shared_ptr<QLockFile>> locks;
    QMap<QString,int> attempts;
    const QString instance=uuid();
    static QString indexKey(const Target& t) {
        return hash((t.identity+"/"+QFileInfo(t.dir).fileName().toCaseFolded()).toUtf8());
    }
    static QJsonObject load(const QString& name) {
        QFile f(name);
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject{};
    }
    void release(const QString& name) {
        locks.remove(name);
        attempts.remove(name);
    }
    static QByteArray bytes(const QJsonObject& j,const QString& key) {
        return QByteArray::fromBase64(j[key].toString().toLatin1());
    }
    bool persist(const QString& name,const QJsonObject& j) {
        QSaveFile file(name);
        auto data=QJsonDocument(j).toJson(QJsonDocument::Compact);
        if (file.open(QIODevice::WriteOnly) && file.write(data)==data.size() && file.commit()) return true;
        qCritical()<<"扫描待办未持久化"<<name<<j["path"]<<file.errorString();
        return false;
    }
    bool commit(const QString& name,QJsonObject& j) {
        const auto path=j["path"].toString();
        Handle parent{directory(QFileInfo(path).absolutePath())};
        if (parent.id().isEmpty() || parent.id()!=j["parent"].toString() || j["conflict"].toBool()) return false;
        const bool first=j["os"].toString().isEmpty();
        // Resolve through the pinned directory, not through a mutable junction a second time.
        auto canonical=parent.resolved();
        if (canonical.isEmpty()) return false;
        canonical+="\\"+QFileInfo(path).fileName();
#ifdef SCAN_CONTROL_TEST
        if (onCreate && first) onCreate(path);
#endif
        Handle file{CreateFileW(canonical.toStdWString().c_str(),GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ,
            nullptr,first?CREATE_NEW:OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
        if (first && file.h==INVALID_HANDLE_VALUE &&
            (GetLastError()==ERROR_FILE_EXISTS || GetLastError()==ERROR_ALREADY_EXISTS ||
             QFileInfo::exists(path))) j["conflict"]=true;
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(file.h,&info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            || info.nNumberOfLinks!=1 || file.id().isEmpty() || info.nFileSizeHigh || info.nFileSizeLow>512*1024*1024)
            return false;
        if (first) {
            j["os"]=file.id();
            persist(name,j);
        }
        if (file.id()!=j["os"].toString() || parent.id()!=dirId(QFileInfo(path).absolutePath())) return false;
        const auto offset=j["size"].toInteger();
        QByteArray before(info.nFileSizeLow,Qt::Uninitialized);
        DWORD n=0;
        if (!ReadFile(file.h,before.data(),before.size(),&n,nullptr) || n!=before.size() ||
            n<offset || hash(before.left(offset))!=j["digest"].toString()) return false;
        const auto pending=bytes(j,"pending");
        if (!pending.startsWith(before.mid(offset))) return false;
        auto tail=pending.mid(n-offset);
#ifdef SCAN_CONTROL_TEST
        if (onVerified) onVerified(path);
#endif
#ifdef SCAN_CONTROL_TEST
        if (fault==Short && !tail.isEmpty()) {
            WriteFile(file.h,tail.constData(),tail.indexOf("中文")>=0?tail.indexOf("中文")+1:tail.size()/2,&n,nullptr);
            return false;
        }
#endif
        if (!tail.isEmpty() && (!WriteFile(file.h,tail.constData(),tail.size(),&n,nullptr) || n!=tail.size())) return false;
#ifdef SCAN_CONTROL_TEST
        if (fault==Flush) return false;
#endif
        if (!FlushFileBuffers(file.h)) return false;
#ifdef SCAN_CONTROL_TEST
        if (fault==Lost) return false;
#endif
        LARGE_INTEGER pos{};
        pos.QuadPart=offset;
        QByteArray verify(pending.size(),Qt::Uninitialized);
        if (!SetFilePointerEx(file.h,pos,nullptr,FILE_BEGIN) ||
            !ReadFile(file.h,verify.data(),verify.size(),&n,nullptr) || n!=verify.size() || verify!=pending) return false;
        j["size"]=offset+pending.size();
        j["digest"]=hash(before.left(offset)+pending);
        j["pending"]="";
        if (!persist(root+"/"+j["key"].toString()+".state",j)) return true;
        QFile::remove(name);
        release(name);
        return true;
    }
public:
#ifdef SCAN_CONTROL_TEST
    enum Fault { None, Short, Flush, Lost } fault=None;
    std::function<void(QString)> onCreate,onVerified;
#endif
    explicit Journal(QString base=QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)+"/diagnostics/scan") : root(base) {
        QDir().mkpath(root);
        for (auto name:QDir(root).entryList({"*.json"},QDir::Files)) {
            name=root+"/"+name;
            QLockFile lock(name+".lock");
            if (!lock.tryLock()) continue;
            QFile f(name);
            if (!f.open(QIODevice::ReadOnly)) continue;
            auto j=QJsonDocument::fromJson(f.readAll()).object();
            f.close();
            if (!j["os"].toString().isEmpty() && !bytes(j,"pending").isEmpty() &&
                name==root+"/"+j["key"].toString()+".json") commit(name,j);
        }
    }
    bool append(const Target& t,QString record,int revision,QString kind,QString body,bool conflict=false) {
        auto leaf=QFileInfo(t.dir).fileName();
        const QString path=t.dir+"/"+leaf+"_scandata.md";
        auto index=t.identity.isEmpty()?hash((path+record).toUtf8()):indexKey(t);
        QString name=root+"/"+index+".json";
        if (!locks.contains(name)) {
            auto lock=std::make_shared<QLockFile>(name+".lock");
            if (lock->tryLock()) locks.insert(name,lock);
            else if (lock->error()==QLockFile::LockFailedError) {
                persist(root+"/"+uuid()+".conflict",{{"path",path},{"parent",t.identity},
                    {"record",record},{"revision",revision},{"body",body},{"error","writer occupied"}});
                return false;
            }
        }
        if (files.size()>128) {
            for (auto i=files.begin();i!=files.end() && files.size()>96;) {
                if (i->value("pending").toString().isEmpty() && i->value("indexed").toBool()) i=files.erase(i);
                else ++i;
            }
        }
        auto& j=files[index];
        if (j.isEmpty()) {
            j=load(name);
            if (j.isEmpty()) j=load(root+"/"+index+".state");
            if (!j.isEmpty() && j["owner"].toString()!=instance &&
                (t.generation || !j["pending"].toString().isEmpty() || !j["open"].toObject().isEmpty())) {
                persist(root+"/"+uuid()+".conflict",{{"path",path},{"parent",t.identity},
                    {"record",record},{"revision",revision},{"body",body},{"error","foreign ownership"}});
                j={};
                release(name);
                return false;
            }
            if (j.isEmpty()) j={{"fileId",uuid()},{"path",path},{"parent",t.identity},{"key",index},
                                {"size",0},{"digest",hash({})}};
            j["owner"]=instance;
        }
        QString id=j["fileId"].toString();
        auto key=record+"/"+QString::number(revision);
        auto content=body.toUtf8();
        if (j.contains(key)) {
            bool ok=j[key].toString()==hash(content) && bytes(j,"pending").isEmpty();
            if (bytes(j,"pending").isEmpty()) release(name);
            if (!ok) qWarning()<<"扫描重复修订冲突或待写"<<key<<path;
            return ok;
        }
        auto open=j["open"].toObject();
        if (kind=="summary") open.remove(record);
        else if (kind!="fragment") open[record]=QJsonObject{{"revision",revision},{"phase",kind},{"evidence",body}};
        j["open"]=open;
        j["indexed"]=false;
        j[key]=hash(content);
        auto seq=j["seq"].toInt()+1;
        j["seq"]=seq;
        if (conflict) j["conflict"]=true;
        auto block=QString("\n<!-- PAE-SCAN v4 fileId=%1 seq=%2 recordId=%3 revision=%4 kind=%5 -->\n")
            .arg(id).arg(seq).arg(record).arg(revision).arg(kind).toUtf8()+content+
            "\n<!-- committed sha256="+hash(content).toLatin1()+" -->\n";
        j["pending"]=QString::fromLatin1((bytes(j,"pending")+block).toBase64());
        persist(name,j);
        if (commit(name,j)) {
            j["indexed"]=!locks.contains(name);
            return true;
        }
        attempts[name]=0;
        j["error"]=QString("identity/IO %1").arg(GetLastError());
        persist(name,j);
        qWarning()<<"扫描记录待写"<<path<<name<<key;
        return false;
    }
    void retry() {
        for (auto& j:files) {
            if (j["pending"].toString().isEmpty()) continue;
            auto name=root+"/"+j["key"].toString()+".json";
            if (attempts.value(name)>=5) continue;
            ++attempts[name];
            if (commit(name,j)) j["indexed"]=!locks.contains(name);
        }
    }
};
}

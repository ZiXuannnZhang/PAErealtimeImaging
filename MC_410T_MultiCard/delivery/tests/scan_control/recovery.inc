void recovery() {
    QTemporaryDir t;t.setAutoRemove(false);
    std::cout<<"RECOVERY ROOT "<<t.path().toStdString()<<"\n";
    using J=scan::Journal;
    for(int phase:{1,2}) for(int test:{0,1,2,3}) {
        auto name=QString("写入-%1-%2").arg(phase).arg(test);
        auto dir=t.filePath(name),base=dir+"/evidence",file=dir+"/"+name+"_scandata.md";
        QDir().mkpath(dir);
        auto target=scan::target(dir);
        {
            J j(base);
            if(phase==2)checkThat(j.append(target,"rec",1,"start","启动参数"));
            j.fault=test==1?J::Flush:test==2?J::Lost:J::Short;
            checkThat(!j.append(target,"rec",phase,"summary","中文终值 400"));
            auto before=readFile(file);
            std::cout<<name.toStdString()<<" injected="<<test<<" before="<<scan::hash(before).toStdString()<<"\n";
            checkThat(QFile::copy(file,base+"/interrupted.bin"));
            for(auto path:QDir(base).entryList({"*.json"},QDir::Files))
                checkThat(QFile::copy(base+"/"+path,base+"/intent.snapshot"));
            if(test==3) {QFile f(file);checkThat(f.open(QIODevice::Append) && f.write("X")==1);}
        }
        auto prior=readFile(file);
        {J restart(base);}
        auto after=readFile(file);
        if(test==3) checkThat(after==prior && !QDir(base).entryList({"*.json"},QDir::Files).isEmpty());
        else checkThat(after.count("<!-- committed")==phase && after.count("中文终值 400")==1);
        {J again(base);}
        checkThat(readFile(file)==after);
        std::cout<<"reopen x2 stable "<<scan::hash(after).toStdString()<<"\n";
    }
    for (auto name:QStringList{"readonly","race","locked","rebuilt"}) {
        auto dir=t.filePath(name);
        QDir().mkpath(dir);
        auto file=dir+"/"+name+"_scandata.md";
        auto target=scan::target(dir);
        J j(t.filePath(name+"-pending"));
        auto intruder=[](QString path){
            QFile f(path);checkThat(f.open(QIODevice::WriteOnly|QIODevice::NewOnly) && f.write("sentinel")==8);
        };
        if (name=="locked") {
            j.onVerified=[](QString path){checkThat(!QFile::rename(path,path+".swap"));};
            checkThat(j.append(target,"a",1,"start","first") && j.append(target,"a",2,"summary","end"));
        } else if (name=="rebuilt") {
            checkThat(j.append(target,"a",1,"start","first"));
            checkThat(QDir().rename(dir,dir+".original"));
            QDir().mkpath(dir);
            intruder(file);
            checkThat(!j.append(target,"a",2,"summary","end") && readFile(file)=="sentinel");
        } else {
            if (name=="race") j.onCreate=intruder;
            else {intruder(file);checkThat(SetFileAttributesW(file.toStdWString().c_str(),FILE_ATTRIBUTE_READONLY));}
            checkThat(!j.append(target,"a",1,"start","first") && readFile(file)=="sentinel");
            if (name=="readonly") SetFileAttributesW(file.toStdWString().c_str(),FILE_ATTRIBUTE_NORMAL);
        }
        std::cout<<"protected "<<name.toStdString()<<" sha256="<<scan::hash(readFile(file)).toStdString()<<"\n";
    }
    {
        auto src=t.filePath("src"),other=t.filePath("other"),link=t.filePath("alias");
        QDir().mkpath(src);QDir().mkpath(other);
        auto junction=[&](QString to) {
            return QProcess::execute("cmd.exe",{"/d","/c","mklink","/J",QDir::toNativeSeparators(link),QDir::toNativeSeparators(to)})==0;
        };
        if (junction(src)) {
            auto target=scan::target(link);
            J j(t.filePath("alias-pending"));
            checkThat(j.append(target,"x",1,"start","start"));
            auto original=readFile(src+"/alias_scandata.md");
            checkThat(QDir().rename(link,link+".old") && junction(other));
            checkThat(!j.append(target,"x",2,"summary","end"));
            checkThat(original==readFile(src+"/alias_scandata.md") && !QFile::exists(other+"/alias_scandata.md"));
            std::cout<<"junction redirected refused\n";
        } else std::cout<<"junction fixture unavailable\n";
    }
    auto dir=t.filePath("owned");QDir().mkpath(dir);
    auto dest=scan::target(dir);
    auto file=dir+"/owned_scandata.md";
    J first(t.filePath("local"));
    checkThat(first.append(dest,"a",1,"start","中文"));
    auto before=readFile(file);
    J second(t.filePath("local"));
    checkThat(!second.append(dest,"b",1,"start","other") && readFile(file)==before);
    checkThat(first.append(dest,"a",2,"summary","完成"));
    auto alias=scan::target(dir+"/../owned");
    checkThat(first.append(alias,"c",1,"summary","same path"));
    checkThat(readFile(file).count("<!-- committed")==3);
    J broken(file+"/not-a-directory");
    checkThat(!broken.append(dest,"x",1,"summary","不可写"));
    checkThat(readFile(file).count("<!-- committed")==3);
    std::cout<<"foreign writer rejected, alias serialized, dual failure preserved file\n";
}

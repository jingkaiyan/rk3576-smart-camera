// Isolated on-card compatibility check, never print row contents.
#include "recording_catalog_store.cpp"
#include "task_store.hpp"
#include <cassert>
#include <iostream>
#include <cstring>
static void sql(const std::string& file,const char* q){
    sqlite3 *db=nullptr;
    assert(sqlite3_open_v2(file.c_str(),&db,SQLITE_OPEN_READWRITE,nullptr)==SQLITE_OK);
    assert(sqlite3_exec(db,q,nullptr,nullptr,nullptr)==SQLITE_OK);
    sqlite3_stmt *st=nullptr;
    assert(sqlite3_prepare_v2(db,"pragma integrity_check",-1,&st,nullptr)==SQLITE_OK);
    assert(sqlite3_step(st)==SQLITE_ROW);
    assert(!strcmp((const char*)sqlite3_column_text(st,0),"ok"));
    sqlite3_finalize(st);sqlite3_close(db);
}
int main(int argc,char**argv){
    assert(argc==2);
    const std::string path="/data/rauc/g6-compat",tasks=path+"/tasks.db",rec=path+"/.recordings.sqlite3";
    const std::string mode=argv[1];
    if(mode=="seed"){
        {rkrobot::Store c(path);rkrobot::SqliteTaskStore t(tasks);}
        sql(tasks,"insert into tasks values(1,'id',1,'client','request',5,1,1,1,1,1,1,0,'legacy','',0,'')");
        sql(rec,"insert into recordings values('recording-old.mp4',1,2,3,4,5,6)");
    }
    {
        rkrobot::Store c(path);
        rkrobot::SqliteTaskStore t(tasks);
        auto rows=t.load(64);
        assert(rows.size()==1);
        assert(rows[0].detail==(mode=="seed"||mode=="upgrade"?"legacy":"upgraded"));
        if(mode=="upgrade")rows[0].detail="upgraded";
        t.save(rows[0]);
    }
    if(mode=="upgrade")sql(rec,"insert into recordings values('recording-new.mp4',7,8,9,10,11,12)");
    sql(rec,mode=="seed"?"select 1":"create temp table chk(n int check(n=2));insert into chk select count(*) from recordings where saved_ms in (6,12)");
    sql(tasks,"select 1");
    std::cout<<"PASS "<<mode<<" tasks and catalog integrity_check=ok\n";
}

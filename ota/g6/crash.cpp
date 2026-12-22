#include "store_compat.hpp"
#include <sys/wait.h>
#include <cassert>
#include <unistd.h>
#include <cstdio>
int main(int argc, char**argv){
    sqlite3* db=nullptr;
    assert(sqlite3_open(argv[1],&db)==SQLITE_OK);
    assert(sqlite3_exec(db,"CREATE TABLE tasks(sequence INTEGER);"
                    "INSERT INTO tasks VALUES(1234)",nullptr,nullptr,nullptr)==SQLITE_OK);
    sqlite3_close(db);
    auto pid=fork();
    assert(pid>=0);
    if(!pid){
        assert(!sqlite3_open(argv[1],&db));
        sqlite3_set_authorizer(db,[](void*,int op,const char*,const char*,const char*,const char*)->int{
            if(op==SQLITE_CREATE_INDEX) _exit(77);
            return SQLITE_OK;
        },nullptr);
        rkrobot::prepareStoreExtension(db,true);
        _exit(1);
    }
    int status;
    assert(waitpid(pid,&status,0)==pid && WIFEXITED(status)&& WEXITSTATUS(status)==77);
    assert(!sqlite3_open(argv[1],&db));
    sqlite3_stmt* st=nullptr;
    assert(!sqlite3_prepare_v2(db,"SELECT sequence FROM tasks WHERE NOT EXISTS("
         "SELECT 1 FROM sqlite_master WHERE name='k7_layout')",-1,&st,nullptr));
    assert(sqlite3_step(st)==SQLITE_ROW && sqlite3_column_int(st,0)==1234);
    sqlite3_finalize(st);
    rkrobot::prepareStoreExtension(db,true);
    sqlite3_close(db);
    puts("PASS SQLite process exit during migration, rollback and retry");
}

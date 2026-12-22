#include "recording_catalog_store.cpp"
#include "task_store.hpp"
#include <cassert>
#include <iostream>
int main(int argc,char** argv) try {
    std::string path(argv[1]);
    rkrobot::Store catalog(path);
    rkrobot::SqliteTaskStore tasks(path+"/tasks.db");
    auto rows=tasks.load(64);
    assert(rows.size()==std::stoul(argv[2]));
    if(!rows.empty()){
        assert(rows[0].detail=="legacy");
        tasks.save(rows[0]);
    }
    return 0;
} catch(const std::exception& e){
    std::cerr<<e.what()<<"\n"; return 2;
}

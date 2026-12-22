#pragma once
#include <sqlite3.h>
#include <stdexcept>

namespace rkrobot {
// Keep the legacy user_version readable throughout the two-slot rollback window.
// Versioned extensions may add indexes, never rewrite rows owned by older code.
inline void prepareStoreExtension(sqlite3* db, bool tasks)
{
    auto run = [db](const char* sql) {
        if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(db));
    };
    run("BEGIN IMMEDIATE");
    try {
        run("CREATE TABLE IF NOT EXISTS k7_layout("
            "singleton INTEGER PRIMARY KEY CHECK(singleton=1),"
            "store TEXT NOT NULL,revision INTEGER NOT NULL,reader_floor INTEGER NOT NULL)");
        run(tasks ? "INSERT OR IGNORE INTO k7_layout VALUES(1,'tasks',1,2)"
                  : "INSERT OR IGNORE INTO k7_layout VALUES(1,'recordings',1,3)");
        sqlite3_stmt* st = nullptr;
        const char* query = tasks ?
            "SELECT 1 FROM k7_layout WHERE singleton=1 AND store='tasks' AND revision=1 AND reader_floor=2" :
            "SELECT 1 FROM k7_layout WHERE singleton=1 AND store='recordings' AND revision=1 AND reader_floor=3";
        if (sqlite3_prepare_v2(db, query, -1, &st, nullptr) != SQLITE_OK)
            throw std::runtime_error("Invalid K7 database layout");
        const bool compatible = sqlite3_step(st)==SQLITE_ROW;
        sqlite3_finalize(st);
        if (!compatible) throw std::runtime_error("Unsupported K7 database layout");
        run(tasks ? "CREATE INDEX IF NOT EXISTS k7_tasks_sequence ON tasks(sequence)"
                  : "CREATE INDEX IF NOT EXISTS k7_recordings_saved ON recordings(saved_ms DESC,name)");
        run("COMMIT");
    } catch (...) {
        sqlite3_exec(db,"ROLLBACK",nullptr,nullptr,nullptr);
        throw;
    }
}
}


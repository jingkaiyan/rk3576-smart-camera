import sqlite3 as sql, subprocess as sp, pathlib, tempfile
out = pathlib.Path('build/g6').resolve()
with tempfile.TemporaryDirectory(dir=out) as tmp:
    def run(binary, count=1, rc=0):
        p = sp.run([out/binary, tmp, str(count)], capture_output=True)
        assert p.returncode == rc, p.stderr
        if rc:
            assert b'Unsupported K7' in p.stderr
    run('legacy',0)
    tasks = pathlib.Path(tmp)/'tasks.db'
    rec = pathlib.Path(tmp)/'.recordings.sqlite3'
    def query(db,s):
        con=sql.connect(db)
        with con:
            result=con.execute(s).fetchall()
        con.close()
        return result
    query(tasks,"insert into tasks values(1,'id',1,'client','request',5,1,1,1,1,1,1,0,'legacy','',0,'')")
    query(rec,"insert into recordings values('old.mp4',1,2,3,4,5,6)")
    run('current')
    query(rec,"insert into recordings values('new.mp4',7,8,9,10,11,12)")
    run('legacy')
    run('current')
    for db,v in [(tasks,2),(rec,3)]:
        assert query(db,'pragma user_version')==[(v,)]
        assert query(db,'pragma integrity_check')==[('ok',)]
        query(db,'update k7_layout set revision=2')
        run('current',rc=2)
        query(db,'update k7_layout set revision=1')
    assert query(rec,'select name from recordings order by saved_ms')==[('old.mp4',),('new.mp4',)]
    print("PASS legacy -> current -> legacy -> current, SQLite 2/3, incompatible extension rejected")

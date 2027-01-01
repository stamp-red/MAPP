-- Frozen historical storage shapes; each numbered section extends its predecessor.
-- Synthetic data only. Do not replace this recipe with today's Project constructor.
-- v1
PRAGMA application_id=0x4d415050;
CREATE TABLE project(id TEXT NOT NULL);
CREATE TABLE revision(id INTEGER PRIMARY KEY, policy TEXT NOT NULL);
CREATE TABLE entry(
    rev INTEGER NOT NULL REFERENCES revision, ordinal INTEGER NOT NULL,
    reason INTEGER NOT NULL, method TEXT, route TEXT, status INTEGER,
    duration REAL, media INTEGER, body INTEGER, content TEXT, PRIMARY KEY(rev,ordinal)
);
INSERT INTO project VALUES ('1234567890abcdef1234567890abcdef');
INSERT INTO revision VALUES (1,'review-v1');
INSERT INTO entry VALUES (1,1,-1,'GET','parcel',200,1.5,2,4,'large'),
                         (1,2,2,NULL,NULL,NULL,NULL,NULL,NULL,NULL),
                         (1,3,-1,'GET','parcel',200,2.0,2,4,'small');
-- v2
ALTER TABLE revision ADD COLUMN evicted INTEGER NOT NULL DEFAULT 0;
UPDATE revision SET evicted=1;
-- v3
CREATE TABLE saved_field(
    rev INTEGER NOT NULL, ordinal INTEGER NOT NULL, side INTEGER NOT NULL,
    position INTEGER NOT NULL, name TEXT NOT NULL, state INTEGER NOT NULL, value TEXT NOT NULL,
    PRIMARY KEY(rev,ordinal,side,position), FOREIGN KEY(rev,ordinal) REFERENCES entry(rev,ordinal)
);
INSERT INTO saved_field VALUES (1,1,0,2,'X-Size',2,'large');
-- v4
ALTER TABLE entry ADD COLUMN derived INTEGER NOT NULL DEFAULT 0;
ALTER TABLE entry ADD COLUMN original BLOB;
UPDATE entry SET original=X'006C61726765' WHERE ordinal=1;
UPDATE entry SET derived=1 WHERE ordinal=3;
-- v5
CREATE TABLE saved_timing(
    rev INTEGER NOT NULL, ordinal INTEGER NOT NULL, started TEXT, utc_seconds INTEGER,
    nanos INTEGER, blocked REAL, dns REAL, connect_ms REAL, ssl REAL,
    send_ms REAL, wait_ms REAL, receive REAL,
    PRIMARY KEY(rev,ordinal), FOREIGN KEY(rev,ordinal) REFERENCES entry(rev,ordinal)
);
INSERT INTO saved_timing(rev,ordinal,started,utc_seconds,nanos,wait_ms)
    VALUES (1,1,'2000-01-01T00:00:00.125Z',946684800,125000000,0.25);
-- v6
CREATE TABLE live_meta(id INTEGER PRIMARY KEY CHECK(id=1), evicted INTEGER NOT NULL,
                       generation INTEGER NOT NULL);
CREATE TABLE live_journal(id INTEGER PRIMARY KEY AUTOINCREMENT, generation INTEGER NOT NULL,
                          outcome INTEGER NOT NULL, payload BLOB NOT NULL);
CREATE TABLE live_revision(id INTEGER PRIMARY KEY, evicted INTEGER NOT NULL);
CREATE TABLE live_revision_entry(rev INTEGER NOT NULL REFERENCES live_revision(id),
                                 ordinal INTEGER NOT NULL, payload BLOB NOT NULL,
                                 PRIMARY KEY(rev,ordinal));
INSERT INTO live_meta VALUES (1,3,4);
INSERT INTO live_revision VALUES (1,3);
-- v7
CREATE TABLE saved_case_id(
    rev INTEGER NOT NULL, ordinal INTEGER NOT NULL, value TEXT NOT NULL, field TEXT NOT NULL,
    PRIMARY KEY(rev,ordinal), FOREIGN KEY(rev,ordinal) REFERENCES entry(rev,ordinal)
);
UPDATE revision SET policy='review-details-v1';
INSERT INTO saved_case_id VALUES (1,1,'parcel-7','entry._mappCaseId');
-- v8
CREATE TABLE event_revision(id INTEGER PRIMARY KEY, policy TEXT NOT NULL);
CREATE TABLE event_record(
    rev INTEGER NOT NULL REFERENCES event_revision, ordinal INTEGER NOT NULL, reason INTEGER NOT NULL,
    protocol INTEGER, stream TEXT, direction INTEGER, observed TEXT, ended TEXT, body INTEGER,
    content TEXT, PRIMARY KEY(rev,ordinal)
);
INSERT INTO event_revision VALUES (1,'review-events-v1');
INSERT INTO event_record VALUES (1,1,-1,1,'parcel',1,NULL,NULL,4,'packed');
-- v9
CREATE TABLE comparison_note(
    result INTEGER PRIMARY KEY, rev INTEGER NOT NULL, a INTEGER NOT NULL, b INTEGER NOT NULL,
    profile INTEGER NOT NULL, second INTEGER NOT NULL, transposed INTEGER NOT NULL,
    line_a INTEGER NOT NULL, line_b INTEGER NOT NULL, name TEXT NOT NULL, author TEXT NOT NULL,
    tags TEXT NOT NULL, note TEXT NOT NULL, bookmarked INTEGER NOT NULL,
    FOREIGN KEY(rev,a) REFERENCES entry(rev,ordinal), FOREIGN KEY(rev,b) REFERENCES entry(rev,ordinal)
);
INSERT INTO comparison_note VALUES (1,1,1,3,0,0,0,0,0,'Size change','Fixture','parcel','Two sizes',1);
-- v10
CREATE TABLE future_only(value TEXT NOT NULL);
INSERT INTO future_only VALUES ('must survive rejection');

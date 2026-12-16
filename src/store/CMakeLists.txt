brs_module(store
    SOURCES op.c db.c apply.c folder.c note.c text.c doc.c blob.c snapshot.c rehome.c
    DEPS brs_util brs_crypto brs_crdt brs_md brs_search brs_blob brs_sqlite
)

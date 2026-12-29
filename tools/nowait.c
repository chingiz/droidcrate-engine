// Loaded into a service of Android (LD_PRELOAD) that asks for another one which may not exist: it gets its answer at once
// instead of after 5 seconds.
typedef struct AIBinder AIBinder;
AIBinder *AServiceManager_checkService(const char *name);
AIBinder *AServiceManager_getService(const char *name) { return AServiceManager_checkService(name); }

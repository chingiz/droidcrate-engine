// SELinux, as far as Android insists on it. Google's images start no service without it. Here it only keeps labels:
// each process and file has one, and every question whether something is allowed gets a yes. Android sees the state
// "permissive".
//
// The labels of Android's own files come with its image, as attributes. Which label a service gets follows Android's
// habit: a program labelled logd_exec runs as logd.
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "world.h"

#define PLACE "/sys/fs/selinux/"
#define KEEP(to, from, n) snprintf(to, sizeof to, "%.*s", (int)strnlen(from, n), from)

// The classes that programs ask about by themselves, and what can be done with them. All others are the kernel's.
static const struct { const char *name, *can; } classes[] = {
    {"security", "compute_av compute_create compute_member check_context load_policy compute_relabel compute_user setenforce setbool setsecparam setcheckreqprot read_policy validate_trans"},
    {"process", "fork transition sigchld sigkill sigstop signull signal ptrace getsched setsched getsession getpgid setpgid getcap setcap share getattr setexec setfscreate noatsecure siginh setrlimit rlimitinh "
        "dyntransition setcurrent execmem execstack execheap setkeycreate setsockcreate getrlimit"},
    {"system", "ipc_info syslog_read syslog_mod syslog_console module_request module_load halt reboot status start stop enable disable reload"},
    {"capability", "chown dac_override"}, {"filesystem", "mount remount unmount getattr relabelfrom relabelto associate"},
    {"file", "ioctl read write create getattr setattr lock relabelfrom relabelto append map unlink link rename execute quotaon mounton audit_access open execmod watch execute_no_trans entrypoint"},
    {"dir", "ioctl read write create getattr setattr lock relabelfrom relabelto append map unlink link rename execute quotaon mounton audit_access open execmod watch add_name remove_name reparent search rmdir"},
    {"fd", "use"}, {"lnk_file", "read getattr"}, {"chr_file", "ioctl read write open getattr map"}, {"blk_file", "ioctl read write open getattr"}, {"sock_file", "write getattr"}, {"fifo_file", "read write getattr"},
    {"property_service", "set"}, {"service_manager", "add find list"}, {"hwservice_manager", "add find list"}, {"binder", "impersonate call set_context_mgr transfer"},
    {"keystore_key", "get_state get insert delete exist list reset password lock unlock is_empty sign verify grant duplicate clear_uid add_auth user_changed gen_unique_id"},
    {"keystore2", "add_auth change_password change_user clear_ns clear_uid delete_all_keys early_boot_ended get_attestation_key get_auth_token get_state list lock pull_metrics report_off_body reset unlock"},
    {"keystore2_key", "convert_storage_key_to_ephemeral delete gen_unique_id get_info grant manage_blob rebind req_forced_op update use use_dev_id"},
    {"debuggerd", "dump_tombstone dump_backtrace"}, {"drmservice", "consumeRights setPlaybackStatus openDecryptSession closeDecryptSession initializeDecryptUnit decrypt finalizeDecryptUnit pread"},
    {"zygote", "specifyids specifyrlimits specifyinvokewith specifyseinfo"},
};
#define PROCESS 2  // its number, one more than its place above

void selinux_fill(void (*file)(const char *name, const void *content, size_t size)) {
    static const char *const fixed[][2] = {{"enforce", "0"}, {"policyvers", "30"}, {"mls", "1"}, {"deny_unknown", "0"}, {"reject_unknown", "0"}, {"checkreqprot", "0"}, {"policy", ""}, {"disable", ""}};
    static const uint32_t status[1024] = {1};  // its layout is number 1, and nothing has changed since the start
    char name[200], number[16];
    for (size_t i = 0; i < sizeof fixed / sizeof *fixed; i++) file(fixed[i][0], fixed[i][1], strlen(fixed[i][1]));
    file("status", status, sizeof status);
    for (size_t i = 0; i < sizeof classes / sizeof *classes; i++) {
        snprintf(name, sizeof name, "class/%s/index", classes[i].name);
        file(name, number, (size_t)snprintf(number, sizeof number, "%zu", i + 1));
        int bit = 1;
        for (const char *at = classes[i].can; *at; bit++) {
            size_t n = strcspn(at, " ");
            snprintf(name, sizeof name, "class/%s/perms/%.*s", classes[i].name, (int)n, at);
            file(name, number, (size_t)snprintf(number, sizeof number, "%d", bit));
            at += n + (at[n] == ' ');
        }
    }
}

// Files that one writes a question to, and then reads the answer
bool selinux_asks(const char *path) {
    static const char names[] = " access create relabel user member context load commit_pending_bools validatetrans ";
    char name[40];
    if (strncmp(path, PLACE, sizeof PLACE - 1)) return false;
    snprintf(name, sizeof name, " %s ", path + sizeof PLACE - 1);
    return strlen(path) < 50 && strstr(names, name);
}
void selinux_answer(const char *path, const char *question, char out[256]) {
    char who[160] = "", what[160] = "", type[160] = "";
    unsigned kind = 0;
    path += sizeof PLACE - 1;
    *out = 0;
    if (!strcmp(path, "access")) strlcpy(out, "ffffffff ffffffff 0 0 1 1", 256);
    else if (!strcmp(path, "context")) strlcpy(out, question, 256);
    else if (sscanf(question, "%159s %159s %u", who, what, &kind) >= 2) {
        if (!strcmp(path, "user")) { snprintf(out, 256, "1%c%s", 0, who); return; }
        sscanf(what, "%*[^:]:%*[^:]:%159[^:]", type);
        size_t n = strlen(type);
        if (strcmp(path, "create")) strlcpy(out, what, 256);
        else if (kind != PROCESS) snprintf(out, 256, "u:object_r:%s:s0", type);
        else if (n > 5 && !strcmp(type + n - 5, "_exec")) snprintf(out, 256, "u:r:%.*s:s0", (int)n - 5, type);
        else strlcpy(out, who, 256);
    }
}

// /proc/PID/attr/…: true if it is known
bool selinux_write(struct proc *p, const char *name, const char *text, size_t n) {
    if (!strcmp(name, "current")) { if (n) KEEP(p->label, text, n); }
    else if (!strcmp(name, "exec")) KEEP(p->label_next, text, n);
    else if (!strcmp(name, "fscreate")) KEEP(p->label_files, text, n);
    else return false;
    return true;
}
const char *selinux_read(struct proc *p, const char *name) {
    return !strcmp(name, "current") || !strcmp(name, "prev") ? p->label : !strcmp(name, "exec") ? p->label_next : !strcmp(name, "fscreate") ? p->label_files : "";
}
// Files of /sys/fs/bpf go by the folder that they are in. Android's network parts insist on it.
const char *selinux_bpf(const char *path, char *out, size_t size) {
    path += *path == '/';
    bool folder = *path && strncmp(path, "prog_", 5) && strncmp(path, "map_", 4);
    snprintf(out, size, "u:object_r:fs_bpf%s%.*s:s0", folder ? "_" : "", folder ? (int)strcspn(path, "/") : 0, path);
    return out;
}
void selinux_exec(void) {
    if (*me->label_next) strlcpy(me->label, me->label_next, sizeof me->label);
    *me->label_next = *me->label_files = 0;
}

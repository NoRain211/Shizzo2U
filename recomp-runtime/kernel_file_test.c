/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "kernel_abi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#ifdef _WIN32
#include <windows.h>
#else
#include "win32_compat.h"
#endif

static int check(const char *name, bool ok)
{
    if (!ok) fprintf(stderr, "kernel file: %s\n", name);
    return ok ? 1 : 0;
}

/* Exercise guest opens so a disc file has the same resolved path and access
   flags as the streaming reads a predicted frame can finish and close. */
static uint32_t open_guest_file(const char *name, uint32_t access, uint32_t disposition)
{
    const uint32_t stack = 0x2c000080u, str = 0x2c000100u, ansi = 0x2c000140u;
    const uint32_t attributes = 0x2c000160u, iosb = 0x2c000180u, out = 0x2c0001a0u;
    const uint32_t len = (uint32_t)strlen(name);
    memcpy(recomp_memory(str, len + 1u), name, len + 1u);
    *recomp_memory_u32(ansi) = len | (len << 16u);
    *recomp_memory_u32(ansi + 4u) = str;
    *recomp_memory_u32(attributes + 4u) = ansi;
    const uint32_t args[] = {0u, out, access, attributes, iosb, 0u, 0u, 3u, disposition, 0u};
    memcpy(recomp_memory(stack, sizeof args), args, sizeof args);
    recomp_runtime.registers.esp = stack;
    recomp_kernel_file(190u)(); /* NtCreateFile */
    return recomp_runtime.registers.eax == 0u ? *recomp_memory_u32(out) : 0u;
}

static bool read_pair(uint32_t handle, const char *expected)
{
    const uint32_t stack = 0x2c000080u, iosb = 0x2c000180u, buffer = 0x2c000200u;
    const uint32_t args[] = {0u, handle, 0u, 0u, 0u, iosb, buffer, 2u, 0u};
    memcpy(recomp_memory(stack, sizeof args), args, sizeof args);
    recomp_runtime.registers.esp = stack;
    recomp_kernel_file(219u)(); /* NtReadFile without an explicit offset */
    return recomp_runtime.registers.eax == 0u && memcmp(recomp_memory(buffer, 2u), expected, 2u) == 0;
}

static int test_disc_rewind(void *open, void *again)
{
    char temp[MAX_PATH], root[MAX_PATH], path[MAX_PATH + 64];
    DWORD length = GetTempPathA(MAX_PATH, temp);
    if (length == 0u || length >= MAX_PATH || !GetTempFileNameA(temp, "rkf", 0u, root) ||
        remove(root) != 0 || !CreateDirectoryA(root, NULL)) return check("temp disc root", false);
    snprintf(path, sizeof path, "%s/stream.bin", root);
    FILE *file = fopen(path, "wb");
    if (file == NULL) {
        RemoveDirectoryA(root);
        return check("disc fixture", false);
    }
    int passed = check("disc data", fputs("ABCDEFGH", file) >= 0);
    passed &= check("disc fixture closed", fclose(file) == 0);

    static uint8_t guest[0x400];
    const RecompMemoryRegion region = {0x2c000000u, sizeof guest, guest};
    const char *saved_root = recomp_disc_root_path;
    recomp_runtime_init(&region, 1u, NULL, 0u, NULL, 0u);
    recomp_kernel_file_reset();
    recomp_kernel_file_set_synchronous_reads(true);
    recomp_disc_root_path = root;

    const char *name = "d:\\stream.bin";
    const uint32_t first = open_guest_file(name, GENERIC_READ, 1u);
    const uint32_t kept = open_guest_file(name, GENERIC_READ, 1u);
    passed &= check("disc opens", first != 0u && kept > first);
    passed &= check("advance cursor", read_pair(first, "AB"));
    recomp_kernel_file_state_save(open);
    passed &= check("disc close", recomp_kernel_close_file(first, 0u) == 0u);
    const uint32_t later = open_guest_file(name, GENERIC_READ, 1u);
    passed &= check("reuse slot", later > kept);
    passed &= check("closed disc restorable", recomp_kernel_file_state_restorable(open));
    recomp_kernel_file_state_restore(open);
    passed &= check("disc restored", !recomp_kernel_file_state_lost());
    passed &= check("later handle dropped", recomp_kernel_close_file(later, 0u) != 0u);
    recomp_kernel_file_state_save(again);
    passed &= check("original slot order", recomp_kernel_file_state_equal(open, again, 0u));
    passed &= check("saved cursor", read_pair(first, "CD"));
    passed &= check("other cursor", read_pair(kept, "AB"));

    /* A closed file from the discarded timeline must not stand in for a
       storage handle that gets its number on replay. */
    const uint32_t discarded = open_guest_file(name, GENERIC_READ, 1u);
    passed &= check("discarded close", recomp_kernel_close_file(discarded, 0u) == 0u);
    passed &= check("close again", recomp_kernel_close_file(first, 0u) == 0u);
    recomp_kernel_file_state_restore(open);
    passed &= check("repeated rewind", !recomp_kernel_file_state_lost() && read_pair(first, "CD"));
    const uint32_t writer = open_guest_file("\\Device\\Harddisk0\\partition5\\write_test.bin",
        GENERIC_READ | GENERIC_WRITE, 3u);
    passed &= check("storage reuses number", writer != 0u && writer == discarded);
    recomp_kernel_file_state_save(again);
    passed &= check("storage close", recomp_kernel_close_file(writer, 0u) == 0u);
    passed &= check("close restored", recomp_kernel_close_file(first, 0u) == 0u);
    passed &= check("close kept", recomp_kernel_close_file(kept, 0u) == 0u);
    passed &= check("closed writer rejected", !recomp_kernel_file_state_restorable(again));
    /* A disc-route read of cache backing must not be cached as immutable. */
    const uint32_t backing = open_guest_file(
        "d:\\.recomp-storage\\partition5\\write_test.bin", GENERIC_READ, 1u);
    passed &= check("storage backing opens", backing != 0u);
    if (backing != 0u) {
        recomp_kernel_file_state_save(again);
        passed &= check("storage backing closes", recomp_kernel_close_file(backing, 0u) == 0u);
        passed &= check("storage backing rejected", !recomp_kernel_file_state_restorable(again));
        recomp_kernel_file_state_restore(again);
        passed &= check("storage backing reports lost", recomp_kernel_file_state_lost());
    }
    /* Multiple trailing separators on the disc root strip cleanly, and a root
       that still ends with a separator (C:\ or /) still recognizes storage. */
    char slashed_root[MAX_PATH + 8], resolved[MAX_PATH + 64], expected[MAX_PATH + 64];
    snprintf(slashed_root, sizeof slashed_root, "%s\\\\", root);
    recomp_disc_root_path = slashed_root;
#ifdef _WIN32
    snprintf(expected, sizeof expected, "%s\\stream.bin", root);
#else
    snprintf(expected, sizeof expected, "%s/stream.bin", root);
#endif
    passed &= check("multi-slash root resolves cleanly",
        recomp_kernel_disc_host_path("d:\\stream.bin", resolved, sizeof resolved) &&
        strcmp(resolved, expected) == 0);
    const uint32_t slashed_backing = open_guest_file(
        "d:\\.recomp-storage\\partition5\\write_test.bin", GENERIC_READ, 1u);
    passed &= check("slashed storage backing opens", slashed_backing != 0u);
    if (slashed_backing != 0u) {
        recomp_kernel_file_state_save(again);
        passed &= check("slashed storage backing closes",
            recomp_kernel_close_file(slashed_backing, 0u) == 0u);
        passed &= check("slashed storage backing rejected",
            !recomp_kernel_file_state_restorable(again));
        recomp_kernel_file_state_restore(again);
        passed &= check("slashed storage backing reports lost", recomp_kernel_file_state_lost());
    }
    recomp_disc_root_path = "C:\\\\\\";
    passed &= check("drive root preserves separator",
        recomp_kernel_disc_host_path("d:\\stream.bin", resolved, sizeof resolved) &&
        strcmp(resolved, "C:\\stream.bin") == 0);
    recomp_disc_root_path = "///";
    passed &= check("posix root preserves separator",
        recomp_kernel_disc_host_path("d:\\stream.bin", resolved, sizeof resolved) &&
        strcmp(resolved, "/stream.bin") == 0);
    char drive_root[4] = {0};
    char backing_host[MAX_PATH + 64];
#ifdef _WIN32
    if (root[0] != '\0' && root[1] == ':') {
        drive_root[0] = root[0];
        drive_root[1] = ':';
        drive_root[2] = '\\';
        snprintf(backing_host, sizeof backing_host,
            "%s\\.recomp-storage\\partition5\\write_test.bin", root);
    }
#else
    if (root[0] == '/') {
        drive_root[0] = '/';
        snprintf(backing_host, sizeof backing_host,
            "%s/.recomp-storage/partition5/write_test.bin", root);
    }
#endif
    if (drive_root[0] != '\0') {
        recomp_disc_root_path = drive_root;
        recomp_kernel_file_alias("alias_backing.bin", backing_host);
        const uint32_t root_sep_backing = open_guest_file(
            "d:\\alias_backing.bin", GENERIC_READ, 1u);
        passed &= check("root-sep storage backing opens", root_sep_backing != 0u);
        if (root_sep_backing != 0u) {
            recomp_kernel_file_state_save(again);
            passed &= check("root-sep storage backing closes",
                recomp_kernel_close_file(root_sep_backing, 0u) == 0u);
            passed &= check("root-sep storage backing rejected",
                !recomp_kernel_file_state_restorable(again));
            recomp_kernel_file_state_restore(again);
            passed &= check("root-sep storage backing reports lost",
                recomp_kernel_file_state_lost());
        }
        recomp_kernel_file_alias("alias_backing.bin", NULL);
#ifdef _WIN32
        char mixed_host[MAX_PATH + 64];
        snprintf(mixed_host, sizeof mixed_host, "%s", backing_host);
        for (char *p = mixed_host; *p != '\0'; ++p) {
            if (*p == '\\') {
                *p = '/';
            }
        }
        recomp_kernel_file_alias("alias_mixed.bin", mixed_host);
        const uint32_t mixed_backing = open_guest_file(
            "d:\\alias_mixed.bin", GENERIC_READ, 1u);
        passed &= check("mixed-sep storage backing opens", mixed_backing != 0u);
        if (mixed_backing != 0u) {
            recomp_kernel_file_state_save(again);
            passed &= check("mixed-sep storage backing closes",
                recomp_kernel_close_file(mixed_backing, 0u) == 0u);
            passed &= check("mixed-sep storage backing rejected",
                !recomp_kernel_file_state_restorable(again));
            recomp_kernel_file_state_restore(again);
            passed &= check("mixed-sep storage backing reports lost",
                recomp_kernel_file_state_lost());
        }
        recomp_kernel_file_alias("alias_mixed.bin", NULL);
#endif
    }
    recomp_disc_root_path = root;
    passed &= check("remove backing file", remove(path) == 0);
    passed &= check("missing file rejected", !recomp_kernel_file_state_restorable(open));
    recomp_kernel_file_state_restore(open);
    passed &= check("missing file reports lost", recomp_kernel_file_state_lost());

    /* A refused rewind releases the handle prepared during restorable. */
    char solo_path[MAX_PATH + 64];
    snprintf(solo_path, sizeof solo_path, "%s/solo.bin", root);
    FILE *solo = fopen(solo_path, "wb");
    bool solo_ok = solo != NULL && fputs("WXYZ", solo) >= 0;
    if (solo != NULL) solo_ok = fclose(solo) == 0 && solo_ok;
    passed &= check("solo fixture", solo_ok);
    if (solo_ok) {
        const uint32_t solo_handle = open_guest_file("d:\\solo.bin", GENERIC_READ, 1u);
        passed &= check("solo opens", solo_handle != 0u);
        recomp_kernel_file_state_save(again);
        passed &= check("solo closes", recomp_kernel_close_file(solo_handle, 0u) == 0u);
        passed &= check("solo restorable", recomp_kernel_file_state_restorable(again));
        HANDLE blocked = CreateFileA(solo_path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        passed &= check("prepared disc file holds sharing", blocked == INVALID_HANDLE_VALUE);
        if (blocked != INVALID_HANDLE_VALUE) CloseHandle(blocked);
        recomp_kernel_file_state_abort();
        HANDLE released = CreateFileA(solo_path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        passed &= check("abort releases prepared disc file", released != INVALID_HANDLE_VALUE);
        if (released != INVALID_HANDLE_VALUE) CloseHandle(released);
        passed &= check("solo restorable after abort", recomp_kernel_file_state_restorable(again));
        recomp_kernel_file_state_restore(again);
        passed &= check("solo restored", !recomp_kernel_file_state_lost() &&
            read_pair(solo_handle, "WX"));
        passed &= check("solo close", recomp_kernel_close_file(solo_handle, 0u) == 0u);
        remove(solo_path);
    }

    recomp_kernel_file_reset();
    recomp_disc_root_path = saved_root;
    recomp_kernel_file_set_synchronous_reads(false);
    snprintf(path, sizeof path, "%s/.recomp-storage/partition5/write_test.bin", root);
    remove(path);
    snprintf(path, sizeof path, "%s/.recomp-storage/partition5", root);
    RemoveDirectoryA(path);
    snprintf(path, sizeof path, "%s/.recomp-storage", root);
    RemoveDirectoryA(path);
    passed &= check("remove temp disc root", RemoveDirectoryA(root) != 0);
    return passed;
}

/* A pathless host handle cannot be reopened. Report its loss only once. */
int recomp_kernel_file_test(void)
{
    char narrow[MAX_PATH + 32];
    wchar_t path[MAX_PATH + 32];
    if (GetTempPathA(MAX_PATH, narrow) == 0u) return check("temp path", false);
    strcat(narrow, "recomp_kernel_file_test.bin");
    FILE *file = fopen(narrow, "wb");
    if (file == NULL || fputs("data", file) < 0 || fclose(file) != 0)
        return check("temp file", false);
    if (mbstowcs(path, narrow, sizeof path / sizeof path[0]) == (size_t)-1)
        return check("wide path", false);

    recomp_kernel_file_reset();
    void *empty = calloc(1u, recomp_kernel_file_state_size());
    void *open = calloc(1u, recomp_kernel_file_state_size());
    void *again = malloc(recomp_kernel_file_state_size());
    int passed = check("state buffers", empty != NULL && open != NULL && again != NULL);
    if (!passed) goto done;
    recomp_kernel_file_state_save(empty);
    const uint32_t kept = recomp_kernel_open_readonly(path, NULL);
    passed &= check("open", kept != 0u);
    /* The snapshot packs the open handles, so stale bytes past them must not matter. */
    memset(open, 0xaa, recomp_kernel_file_state_size());
    recomp_kernel_file_state_save(open);
    memset(again, 0x55, recomp_kernel_file_state_size());
    recomp_kernel_file_state_save(again);
    passed &= check("equal saves compare equal", recomp_kernel_file_state_equal(open, again, 0u));
    passed &= check("open and empty differ", !recomp_kernel_file_state_equal(open, empty, 0u));

    /* A handle opened after the save is dropped; nothing is lost. */
    const uint32_t later = recomp_kernel_open_readonly(path, NULL);
    passed &= check("second open", later != 0u);
    passed &= check("open state not restorable", recomp_kernel_file_state_restorable(open));
    recomp_kernel_file_state_restore(open);
    passed &= check("clean restore reports lost", !recomp_kernel_file_state_lost());
    passed &= check("later handle survived restore",
        recomp_kernel_close_file(later, 0u) != 0u);

    /* NtFlushBuffersFile: stdcall (handle, IoStatusBlock). */
    static uint8_t guest[0x100];
    const RecompMemoryRegion region = {0x2b000000u, sizeof guest, guest};
    recomp_runtime_init(&region, 1u, NULL, 0u, NULL, 0u);
    RecompFunction flush = recomp_kernel_file(198u);
    passed &= check("flush lookup", flush != NULL);
    for (int known = 1; flush != NULL && known >= 0; --known) {
        *recomp_memory_u32(0x2b000080u) = 0u;
        *recomp_memory_u32(0x2b000084u) = known ? kept : 0xdeadbeefu;
        *recomp_memory_u32(0x2b000088u) = 0x2b0000c0u;
        *recomp_memory_u32(0x2b0000c4u) = 0x5a5a5a5au;
        recomp_runtime.registers.esp = 0x2b000080u;
        flush();
        const uint32_t status = known ? 0u : 0xc0000008u;
        passed &= check("flush status", recomp_runtime.registers.eax == status);
        passed &= check("flush iosb", *recomp_memory_u32(0x2b0000c0u) == status &&
            *recomp_memory_u32(0x2b0000c4u) == 0u);
        passed &= check("flush stdcall", recomp_runtime.registers.esp == 0x2b00008cu);
    }

    passed &= check("close", recomp_kernel_close_file(kept, 0u) == 0u);
    passed &= check("closed state restorable", !recomp_kernel_file_state_restorable(open));
    passed &= check("empty state not restorable", recomp_kernel_file_state_restorable(empty));
    recomp_kernel_file_state_restore(open);
    passed &= check("closed handle not reported", recomp_kernel_file_state_lost());
    passed &= check("lost reported twice", !recomp_kernel_file_state_lost());

    /* Each restore starts clean: an unread flag does not leak into the next. */
    recomp_kernel_file_state_restore(open);
    recomp_kernel_file_state_restore(empty);
    passed &= check("flag survived a clean restore", !recomp_kernel_file_state_lost());
    passed &= test_disc_rewind(open, again);

    /* Opt-in virtual-FS guard: d:\doa2.txt is visible by default and hidden when enabled. */
    {
        char disc_dir[MAX_PATH + 32];
        char flag_file[MAX_PATH + 64];
        if (GetTempPathA(MAX_PATH, disc_dir) != 0u) {
            strcat(disc_dir, "recomp_kernel_doa2_flag_test");
            CreateDirectoryA(disc_dir, NULL);
            snprintf(flag_file, sizeof flag_file, "%s/doa2.txt", disc_dir);
            FILE *ff = fopen(flag_file, "wb");
            if (ff != NULL) {
                fputs("1", ff);
                fclose(ff);
            }
            const char *saved_root = recomp_disc_root_path;
            const bool saved_hide = recomp_kernel_hide_doa2_flag;
            recomp_disc_root_path = disc_dir;

            static uint8_t open_guest[0x200];
            const RecompMemoryRegion open_region = {0x2b100000u, sizeof open_guest, open_guest};
            recomp_runtime_init(&open_region, 1u, NULL, 0u, NULL, 0u);
            RecompFunction open_fn = recomp_kernel_file(202u);
            passed &= check("NtOpenFile lookup", open_fn != NULL);
            if (open_fn != NULL) {
                const char *guest_name = "\\??\\D:\\doa2.txt";
                const uint16_t name_len = (uint16_t)strlen(guest_name);
                memcpy(recomp_memory(0x2b100100u, name_len + 1u), guest_name, name_len + 1u);
                *recomp_memory_u16(0x2b1000e0u) = name_len;
                *recomp_memory_u16(0x2b1000e2u) = name_len + 1u;
                *recomp_memory_u32(0x2b1000e4u) = 0x2b100100u;
                *recomp_memory_u32(0x2b1000c0u) = 0u;           /* RootDirectory */
                *recomp_memory_u32(0x2b1000c4u) = 0x2b1000e0u;  /* ObjectName */
                *recomp_memory_u32(0x2b1000c8u) = 0x40u;        /* OBJ_CASE_INSENSITIVE */

                for (int hide = 0; hide <= 1; ++hide) {
                    recomp_kernel_hide_doa2_flag = (hide != 0);
                    *recomp_memory_u32(0x2b1000a0u) = 0u; /* FileHandle out */
                    *recomp_memory_u32(0x2b100080u) = 0u; /* return addr */
                    *recomp_memory_u32(0x2b100084u) = 0x2b1000a0u; /* FileHandle */
                    *recomp_memory_u32(0x2b100088u) = 0x80100080u; /* DesiredAccess */
                    *recomp_memory_u32(0x2b10008cu) = 0x2b1000c0u; /* ObjectAttributes */
                    *recomp_memory_u32(0x2b100090u) = 0x2b1000b0u; /* IoStatusBlock */
                    *recomp_memory_u32(0x2b100094u) = 1u;          /* ShareAccess */
                    *recomp_memory_u32(0x2b100098u) = 0x20u;       /* OpenOptions */
                    recomp_runtime.registers.esp = 0x2b100080u;
                    open_fn();
                    if (hide == 0) {
                        passed &= check("doa2.txt visible by default", recomp_runtime.registers.eax == 0u);
                        uint32_t h = *recomp_memory_u32(0x2b1000a0u);
                        if (h != 0u) (void)recomp_kernel_close_file(h, 0u);
                    } else {
                        passed &= check("doa2.txt hidden when enabled",
                            recomp_runtime.registers.eax == 0xc0000034u);
                    }
                }
            }
            recomp_disc_root_path = saved_root;
            recomp_kernel_hide_doa2_flag = saved_hide;
            remove(flag_file);
            RemoveDirectoryA(disc_dir);
        }
    }

    /* Profile save paths must not auto-create missing parent directories on
       NtCreateFile(FILE_OPEN_IF), and FILE_CREATE on an existing directory
       must report STATUS_OBJECT_NAME_COLLISION (XCreateSaveGame contract). */
    {
        char disc_dir[MAX_PATH + 32];
        char p_storage[MAX_PATH + 64];
        char p_part1[MAX_PATH + 80];
        char p_udata[MAX_PATH + 96];
        char p_title[MAX_PATH + 112];
        char p_save[MAX_PATH + 128];
        char p_meta[MAX_PATH + 144];
        if (GetTempPathA(MAX_PATH, disc_dir) != 0u) {
            strcat(disc_dir, "recomp_kernel_save_meta_test");
            snprintf(p_storage, sizeof p_storage, "%s\\.recomp-storage", disc_dir);
            snprintf(p_part1, sizeof p_part1, "%s\\partition1", p_storage);
            snprintf(p_udata, sizeof p_udata, "%s\\UDATA", p_part1);
            snprintf(p_title, sizeof p_title, "%s\\54430006", p_udata);
            snprintf(p_save, sizeof p_save, "%s\\408E2287C4E5", p_title);
            snprintf(p_meta, sizeof p_meta, "%s\\SaveMeta.xbx", p_save);
            remove(p_meta);
            RemoveDirectoryA(p_save);
            CreateDirectoryA(disc_dir, NULL);
            CreateDirectoryA(p_storage, NULL);
            CreateDirectoryA(p_part1, NULL);
            CreateDirectoryA(p_udata, NULL);
            CreateDirectoryA(p_title, NULL);

            const char *saved_root = recomp_disc_root_path;
            recomp_disc_root_path = disc_dir;

            static uint8_t create_guest[0x300];
            const RecompMemoryRegion create_region = {0x2b200000u, sizeof create_guest, create_guest};
            recomp_runtime_init(&create_region, 1u, NULL, 0u, NULL, 0u);
            RecompFunction create_fn = recomp_kernel_file(190u);
            passed &= check("NtCreateFile lookup", create_fn != NULL);
            if (create_fn != NULL) {
                const char *meta_guest =
                    "\\Device\\Harddisk0\\partition1\\UDATA\\54430006\\408E2287C4E5\\SaveMeta.xbx";
                const char *dir_guest =
                    "\\Device\\Harddisk0\\partition1\\UDATA\\54430006\\408E2287C4E5";

                /* 1. Probe missing save folder with FILE_OPEN_IF (3). */
                uint16_t len = (uint16_t)strlen(meta_guest);
                memcpy(recomp_memory(0x2b200140u, len + 1u), meta_guest, len + 1u);
                *recomp_memory_u16(0x2b200120u) = len;
                *recomp_memory_u16(0x2b200122u) = len + 1u;
                *recomp_memory_u32(0x2b200124u) = 0x2b200140u;
                *recomp_memory_u32(0x2b200100u) = 0u;
                *recomp_memory_u32(0x2b200104u) = 0x2b200120u;
                *recomp_memory_u32(0x2b200108u) = 0x40u;

                *recomp_memory_u32(0x2b2000e0u) = 0u; /* FileHandle out */
                *recomp_memory_u32(0x2b200080u) = 0u; /* ret */
                *recomp_memory_u32(0x2b200084u) = 0x2b2000e0u; /* FileHandle */
                *recomp_memory_u32(0x2b200088u) = 0x80100000u; /* GENERIC_READ | SYNCHRONIZE */
                *recomp_memory_u32(0x2b20008cu) = 0x2b200100u; /* ObjectAttributes */
                *recomp_memory_u32(0x2b200090u) = 0x2b2000f0u; /* IoStatusBlock */
                *recomp_memory_u32(0x2b200094u) = 0u;          /* AllocationSize */
                *recomp_memory_u32(0x2b200098u) = 4u;          /* FileAttributes */
                *recomp_memory_u32(0x2b20009cu) = 0u;          /* ShareAccess */
                *recomp_memory_u32(0x2b2000a0u) = 3u;          /* FILE_OPEN_IF */
                *recomp_memory_u32(0x2b2000a4u) = 0x20u;       /* CreateOptions */
                recomp_runtime.registers.esp = 0x2b200080u;
                create_fn();
                passed &= check("missing save parent returns STATUS_OBJECT_PATH_NOT_FOUND",
                    recomp_runtime.registers.eax == 0xc000003au);
                passed &= check("missing save parent not auto-created",
                    GetFileAttributesA(p_save) == INVALID_FILE_ATTRIBUTES);

                /* 2. Create save folder with FILE_CREATE (2) | FILE_DIRECTORY_FILE (1). */
                len = (uint16_t)strlen(dir_guest);
                memcpy(recomp_memory(0x2b200140u, len + 1u), dir_guest, len + 1u);
                *recomp_memory_u16(0x2b200120u) = len;
                *recomp_memory_u16(0x2b200122u) = len + 1u;
                *recomp_memory_u32(0x2b2000e0u) = 0u;
                *recomp_memory_u32(0x2b200088u) = 0x00100001u;
                *recomp_memory_u32(0x2b2000a0u) = 2u; /* FILE_CREATE */
                *recomp_memory_u32(0x2b2000a4u) = 1u; /* FILE_DIRECTORY_FILE */
                recomp_runtime.registers.esp = 0x2b200080u;
                create_fn();
                passed &= check("save dir FILE_CREATE succeeds", recomp_runtime.registers.eax == 0u);
                {
                    uint32_t dh = *recomp_memory_u32(0x2b2000e0u);
                    if (dh != 0u) (void)recomp_kernel_close_file(dh, 0u);
                }

                /* 3. Second FILE_CREATE on existing save folder collides. */
                *recomp_memory_u32(0x2b2000e0u) = 0u;
                recomp_runtime.registers.esp = 0x2b200080u;
                create_fn();
                passed &= check("existing save dir FILE_CREATE collides",
                    recomp_runtime.registers.eax == 0xc0000035u);

                /* 4. Now SaveMeta.xbx creation inside existing folder succeeds. */
                len = (uint16_t)strlen(meta_guest);
                memcpy(recomp_memory(0x2b200140u, len + 1u), meta_guest, len + 1u);
                *recomp_memory_u16(0x2b200120u) = len;
                *recomp_memory_u16(0x2b200122u) = len + 1u;
                *recomp_memory_u32(0x2b2000e0u) = 0u;
                *recomp_memory_u32(0x2b200088u) = 0xc0100000u; /* GENERIC_READ | GENERIC_WRITE */
                *recomp_memory_u32(0x2b2000a0u) = 3u;          /* FILE_OPEN_IF */
                *recomp_memory_u32(0x2b2000a4u) = 0x20u;
                recomp_runtime.registers.esp = 0x2b200080u;
                create_fn();
                passed &= check("SaveMeta.xbx create succeeds once parent exists",
                    recomp_runtime.registers.eax == 0u);
                {
                    uint32_t fh = *recomp_memory_u32(0x2b2000e0u);
                    if (fh != 0u) (void)recomp_kernel_close_file(fh, 0u);
                }
            }
            recomp_disc_root_path = saved_root;
            remove(p_meta);
            RemoveDirectoryA(p_save);
            RemoveDirectoryA(p_title);
            RemoveDirectoryA(p_udata);
            RemoveDirectoryA(p_part1);
            RemoveDirectoryA(p_storage);
            RemoveDirectoryA(disc_dir);
        }
    }

done:
    free(empty);
    free(open);
    free(again);
    recomp_kernel_file_reset();
    remove(narrow);
    return passed;
}

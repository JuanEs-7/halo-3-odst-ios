// port/sdk/apple/ios: reads the player's Halo 3: ODST Campaign Disc 1 (XDVDFS, as Xdvdfs.java and DiscImport.java do on
// Android), either as an image or as the copy an Xbox 360 makes when it installs a disc to a USB drive. Everything lands in a staging folder first and is moved into place only once whole, so an import cut
// short never leaves a half-written map behind.
#include "platform_ios.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

enum { k_sector = 2048, k_path = 1024, k_most_files = 50000, k_most_nodes = 100000, k_copy = 1 << 20 };
#define STAGE ".odst-import"
#define PUBLISH ".publish" // in the staging folder once every file is there

typedef struct {
    char *path;
    unsigned long long offset, size;
} disc_file;

// An installed disc is a header file and, in a folder named after it plus ".data", the disc's sectors in fragments.
// Each fragment holds a 4 KB table of hashes, then groups of another such table and 0x198 sectors.
enum { k_hashes = 0x1000, k_group = 0x198, k_groups = 0xcb, k_fragment = k_group * k_groups, k_most_fragments = 128 };

typedef struct {
    int files_open, installed;
    int descriptors[k_most_fragments]; // one for an image
    unsigned long long first; // an installed disc: the sector its data starts with
    unsigned long long length, base;
    disc_file *files;
    unsigned count, nodes;
    char *error;
    unsigned long error_size;
} disc;

static int fail(disc *d, const char *message, const char *detail)
{
    snprintf(d->error, d->error_size, "%s%s", message, detail ? detail : "");
    return 0;
}

static unsigned le16(const unsigned char *p) { return p[0] | (unsigned)p[1] << 8; }
static unsigned long long le32(const unsigned char *p) { return le16(p) | (unsigned long long)le16(p + 2) << 16; }
static unsigned long long be32(const unsigned char *p)
{
    return (unsigned long long)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3];
}

static int read_at(int descriptor, void *buffer, size_t size, unsigned long long offset)
{
    for (size_t done = 0; done < size;) {
        const ssize_t n = pread(descriptor, (char *)buffer + done, size - done, (off_t)(offset + done));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return 0;
        done += (size_t)n;
    }
    return 1;
}

static int read_disc(const disc *d, void *buffer, size_t size, unsigned long long offset)
{
    if (!d->installed)
        return read_at(d->descriptors[0], buffer, size, offset);
    for (size_t done = 0; done < size;) {
        const unsigned long long at = offset + done, sector = at / k_sector;
        if (sector < d->first)
            return 0;
        const unsigned long long fragment = (sector - d->first) / k_fragment;
        const unsigned in = (unsigned)((sector - d->first) % k_fragment), skip = (unsigned)(at % k_sector);
        size_t run = (size_t)(k_group - in % k_group) * k_sector - skip; // up to the next table
        if (run > size - done)
            run = size - done;
        if (fragment >= (unsigned)d->files_open ||
            !read_at(d->descriptors[fragment], (char *)buffer + done, run,
                     2ull * k_hashes + (unsigned long long)in * k_sector + (unsigned long long)(in / k_group) * k_hashes + skip))
            return 0;
        done += run;
    }
    return 1;
}

static int game_folder(const char *path)
{
    static const char *const names[] = { "maps", "bink", "waves" };
    for (unsigned i = 0; i < 3; i++) {
        const size_t length = strlen(names[i]);
        if (strncmp(path, names[i], length) == 0 && (path[length] == 0 || path[length] == '/'))
            return 1;
    }
    return 0;
}

static int add_file(disc *d, const char *path, unsigned long long offset, unsigned long long size)
{
    if (strcmp(path, "default.xex") != 0 && !(strchr(path, '/') && game_folder(path)))
        return 1;
    if (d->count >= k_most_files)
        return fail(d, "Too many files on the disc.", 0);
    if (d->count % 256 == 0) {
        disc_file *grown = realloc(d->files, (d->count + 256) * sizeof(*grown));
        if (!grown)
            return fail(d, "Out of memory.", 0);
        d->files = grown;
    }
    char *copy = strdup(path);
    if (!copy)
        return fail(d, "Out of memory.", 0);
    d->files[d->count++] = (disc_file){ copy, offset, size };
    return 1;
}

// One directory table: a binary tree of entries, whose links are in units of four bytes.
static int read_directory(disc *d, const char *prefix, unsigned long long sector, unsigned long long size, int depth)
{
    if (size == 0)
        return 1;
    const unsigned long long offset = d->base + sector * k_sector;
    if (depth > 16 || size > 1024 * 1024 || offset > d->length || size > d->length - offset)
        return fail(d, "The disc image has an invalid directory.", 0);
    unsigned char *table = malloc(size), *visited = calloc(1, size);
    unsigned *pending = malloc((size / 4 + 2) * 2 * sizeof(unsigned)); // each entry adds at most its two links
    int ok = table && visited && pending;
    if (!ok)
        fail(d, "Out of memory.", 0);
    else if (!(ok = read_disc(d, table, size, offset)))
        fail(d, "The disc image is incomplete.", 0);
    unsigned waiting = 0;
    if (ok)
        pending[waiting++] = 0;
    while (ok && waiting) {
        const unsigned at = pending[--waiting];
        if ((unsigned long long)at + 14 > size || visited[at] || at % 4 || ++d->nodes > k_most_nodes) {
            ok = fail(d, "The disc image has an invalid directory entry.", 0);
            break;
        }
        visited[at] = 1;
        const unsigned char *entry = table + at;
        const unsigned left = le16(entry), right = le16(entry + 2), length = entry[13];
        if (left == 0xffff) // padding at the end of a sector
            continue;
        if (left)
            pending[waiting++] = left * 4;
        if (right)
            pending[waiting++] = right * 4;
        char path[k_path];
        const size_t start = strlen(prefix);
        if ((unsigned long long)at + 14 + length > size || length == 0 || start + length + 2 > sizeof(path)) {
            ok = fail(d, "The disc image has an invalid file name.", 0);
            break;
        }
        memcpy(path, prefix, start);
        for (unsigned i = 0; i < length; i++) {
            const unsigned char c = entry[14 + i];
            if (c < 0x20 || c >= 0x7f || c == '/' || c == '\\')
                ok = 0;
            path[start + i] = (char)tolower(c);
        }
        path[start + length] = 0;
        if (!ok || strcmp(path + start, ".") == 0 || strcmp(path + start, "..") == 0) {
            ok = fail(d, "The disc image has an invalid file name.", 0);
            break;
        }
        const unsigned long long child = le32(entry + 4), bytes = le32(entry + 8);
        if (entry[12] & 0x10) {
            if (game_folder(path)) {
                strcat(path, "/");
                ok = read_directory(d, path, child, bytes, depth + 1);
            }
        } else {
            const unsigned long long data = d->base + child * k_sector;
            if (bytes && (data > d->length || bytes > d->length - data))
                ok = fail(d, "The disc image is cut short: ", path);
            else
                ok = add_file(d, path, data, bytes);
        }
    }
    free(table);
    free(visited);
    free(pending);
    return ok;
}

static int find_partition(disc *d)
{
    static const char magic[] = "MICROSOFT*XBOX*MEDIA";
    static const unsigned long long bases[] = { 0, 0x0fd90000, 0x02080000, 0x18300000 };
    for (unsigned i = 0; i < (d->installed ? 2 : 4); i++) {
        // An installed disc's volume descriptor is the first sector there is, or the usual one.
        const unsigned long long at = d->installed ? (d->first + i * 32) * k_sector : bases[i] + 32 * k_sector;
        unsigned char header[k_sector];
        if (at + k_sector > d->length || !read_disc(d, header, k_sector, at) || memcmp(header, magic, 20) != 0 ||
            (!d->installed && memcmp(header + 0x7ec, magic, 20) != 0))
            continue;
        d->base = d->installed ? 0 : bases[i];
        return read_directory(d, "", le32(header + 20), le32(header + 24), 0);
    }
    return fail(d, d->installed ? "That Xbox 360 copy is damaged or incomplete."
                                : "No Xbox game partition found. Choose an uncompressed Xbox 360 disc ISO.", 0);
}

static int has(const disc *d, const char *path)
{
    for (unsigned i = 0; i < d->count; i++)
        if (strcmp(d->files[i].path, path) == 0)
            return 1;
    return 0;
}

static int make_parents(char *path)
{
    for (char *p = strchr(path + 1, '/'); p; p = strchr(p + 1, '/')) {
        *p = 0;
        const int failed = mkdir(path, 0755) != 0 && errno != EEXIST;
        *p = '/';
        if (failed)
            return 0;
    }
    return 1;
}

// A retail map: "head", version 11 and ODST's build name.
static int retail_map(const char *path)
{
    unsigned char header[0x13c];
    struct stat info;
    const int file = open(path, O_RDONLY);
    if (file < 0)
        return 0;
    const int whole = fstat(file, &info) == 0 && read_at(file, header, sizeof(header), 0);
    close(file);
    if (!whole || be32(header) != 0x68656164 || be32(header + 4) != 11)
        return 0;
    const unsigned long long declared = be32(header + 8);
    char build[33] = { 0 };
    memcpy(build, header + 0x11c, 32);
    return declared >= sizeof(header) && declared <= (unsigned long long)info.st_size && strstr(build, "atlas_relea") != 0;
}

static int starts_with(const char *path, const char *text)
{
    char start[8];
    const int file = open(path, O_RDONLY);
    if (file < 0)
        return 0;
    const int same = read_at(file, start, strlen(text), 0) && memcmp(start, text, strlen(text)) == 0;
    close(file);
    return same;
}

static int copy_file(disc *d, const disc_file *from, const char *to, char *buffer, port_ios_progress progress,
                     void *context, unsigned long long before, unsigned long long total)
{
    const int file = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (file < 0)
        return fail(d, "Cannot write ", from->path);
    int ok = 1;
    for (unsigned long long done = 0; ok && done < from->size;) {
        const unsigned long long left = from->size - done;
        const size_t size = left < k_copy ? (size_t)left : k_copy;
        if (!read_disc(d, buffer, size, from->offset + done))
            ok = fail(d, "Cannot read from the disc image: ", from->path);
        for (size_t put = 0; ok && put < size;) {
            const ssize_t n = write(file, buffer + put, size - put);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                ok = fail(d, errno == ENOSPC ? "Not enough free space for " : "Cannot write ", from->path);
            else
                put += (size_t)n;
        }
        done += size;
        if (ok && progress && !progress(context, from->path, before + done, total))
            ok = fail(d, "Import canceled.", 0);
    }
    if (close(file) != 0 && ok)
        ok = fail(d, "Cannot write ", from->path);
    return ok;
}

// Moves everything in from into to (or deletes it, without one), then removes from.
static int drain(const char *from, const char *to)
{
    if (to && mkdir(to, 0755) != 0 && errno != EEXIST)
        return 0;
    DIR *folder = opendir(from);
    if (!folder)
        return 0;
    int ok = 1;
    for (struct dirent *entry; (entry = readdir(folder)) != 0;) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0 || strcmp(entry->d_name, PUBLISH) == 0)
            continue;
        char source[k_path * 2], target[k_path * 2];
        struct stat info;
        snprintf(source, sizeof(source), "%s/%s", from, entry->d_name);
        if (to)
            snprintf(target, sizeof(target), "%s/%s", to, entry->d_name);
        if (lstat(source, &info) != 0)
            ok = 0;
        else if (S_ISDIR(info.st_mode))
            ok &= drain(source, to ? target : 0);
        else
            ok &= (to ? rename(source, target) : unlink(source)) == 0;
    }
    closedir(folder);
    if (!ok)
        return 0;
    char marker[k_path * 2];
    snprintf(marker, sizeof(marker), "%s/%s", from, PUBLISH);
    unlink(marker);
    return rmdir(from) == 0;
}

void port_ios_import_recover(const char *root)
{
    char stage[k_path], marker[k_path * 2];
    snprintf(stage, sizeof(stage), "%s/%s", root, STAGE);
    snprintf(marker, sizeof(marker), "%s/%s", stage, PUBLISH);
    if (access(stage, F_OK) == 0)
        drain(stage, access(marker, F_OK) == 0 ? root : 0);
}

// Whether this is the disc the game needs.
static int identify(disc *d)
{
    if (has(d, "maps/005_intro.map"))
        return fail(d, "This is a Halo 3 disc. Choose Halo 3: ODST Campaign Disc 1.", 0);
    if (has(d, "maps/midship.map") || has(d, "maps/armory.map"))
        return fail(d, "This is Halo 3: ODST Disc 2 (Multiplayer). Choose Campaign Disc 1.", 0);
    static const char *const required[] = { "default.xex", "maps/mainmenu.map", "maps/h100.map" };
    for (unsigned i = 0; i < 3; i++)
        if (!has(d, required[i]))
            return fail(d, "This is not Halo 3: ODST Campaign Disc 1. Missing ", required[i]);
    return 1;
}

static int install(disc *d, const char *root, port_ios_progress progress, void *context)
{
    unsigned long long total = 0, done = 0;
    for (unsigned i = 0; i < d->count; i++)
        total += d->files[i].size;
    struct statvfs space;
    if (statvfs(root, &space) == 0 && total > (unsigned long long)space.f_bavail * space.f_frsize) {
        char need[32];
        snprintf(need, sizeof(need), "%llu MB.", (total - (unsigned long long)space.f_bavail * space.f_frsize) / 1000000 + 1);
        return fail(d, "Not enough free space. Free at least another ", need);
    }
    char stage[k_path], path[k_path * 2];
    snprintf(stage, sizeof(stage), "%s/%s", root, STAGE);
    if (mkdir(stage, 0755) != 0)
        return fail(d, "Cannot write to the app's storage.", 0);
    char *buffer = malloc(k_copy);
    int ok = buffer ? 1 : fail(d, "Out of memory.", 0);
    for (unsigned i = 0; ok && i < d->count; i++) {
        const disc_file *file = &d->files[i];
        snprintf(path, sizeof(path), "%s/%s", stage, file->path);
        if (!make_parents(path)) {
            ok = fail(d, "Cannot write ", file->path);
            break;
        }
        ok = copy_file(d, file, path, buffer, progress, context, done, total);
        done += file->size;
        const char *extension = strrchr(file->path, '.');
        if (ok && extension && strcmp(extension, ".map") == 0 && !retail_map(path))
            ok = fail(d, "Not a retail Halo 3: ODST map: ", file->path);
        if (ok && strcmp(file->path, "default.xex") == 0 && !starts_with(path, "XEX2"))
            ok = fail(d, "default.xex is not an Xbox 360 executable.", 0);
    }
    free(buffer);
    if (ok) {
        snprintf(path, sizeof(path), "%s/%s", stage, PUBLISH);
        const int marker = open(path, O_WRONLY | O_CREAT, 0644);
        if (marker < 0)
            ok = fail(d, "Cannot write to the app's storage.", 0);
        else
            close(marker);
    }
    if (!drain(stage, ok ? root : 0) && ok)
        ok = fail(d, "Cannot move the imported files into place.", 0);
    return ok;
}

static void close_disc(disc *d)
{
    for (int i = 0; i < d->files_open; i++)
        close(d->descriptors[i]);
    for (unsigned i = 0; i < d->count; i++)
        free(d->files[i].path);
    free(d->files);
    d->files = 0;
    d->files_open = d->installed = 0;
    d->count = d->nodes = 0;
    d->first = d->length = d->base = 0;
}

static int open_image(disc *d, const char *path)
{
    struct stat info;
    const int file = open(path, O_RDONLY);
    if (file < 0)
        return fail(d, "Cannot open the disc image.", 0);
    d->descriptors[d->files_open++] = file;
    if (fstat(file, &info) != 0 || !S_ISREG(info.st_mode))
        return fail(d, "Cannot read the disc image.", 0);
    d->length = (unsigned long long)info.st_size;
    return find_partition(d) && identify(d);
}

// data is the ".data" folder, beside its header file.
static int open_installed(disc *d, const char *data)
{
    unsigned char header[0x3ad];
    char path[k_path * 2];
    snprintf(path, sizeof(path), "%.*s", (int)(strlen(data) - 5), data);
    const int file = open(path, O_RDONLY);
    const int whole = file >= 0 && read_at(file, header, sizeof(header), 0);
    if (file >= 0)
        close(file);
    if (!whole)
        return fail(d, "The file beside the .data folder is missing. Copy the folder that holds both.", 0);
    const unsigned long long count = be32(header + 0x39d);
    if ((memcmp(header, "CON ", 4) != 0 && memcmp(header, "LIVE", 4) != 0 && memcmp(header, "PIRS", 4) != 0) ||
        be32(header + 0x3a9) != 1 || count == 0 || count > k_most_fragments)
        return fail(d, "That is not a disc installed by an Xbox 360.", 0);
    d->installed = 1;
    // The descriptor counts in pairs of sectors. With its "enhanced" layout the volume descriptor comes just before.
    const unsigned long long start = 2ull * (header[0x395] | (unsigned)header[0x396] << 8 | (unsigned)header[0x397] << 16);
    const unsigned enhanced = header[0x391] & 0x40 ? 2 : 0;
    if (start < enhanced)
        return fail(d, "That Xbox 360 copy is damaged or incomplete.", 0);
    d->first = start - enhanced;
    unsigned long long sectors = 0;
    for (unsigned i = 0; i < count; i++) {
        struct stat info;
        snprintf(path, sizeof(path), "%s/Data%04u", data, i);
        const int fragment = open(path, O_RDONLY);
        if (fragment < 0)
            return fail(d, "The Xbox 360 copy is incomplete. Missing ", strrchr(path, '/') + 1);
        d->descriptors[d->files_open++] = fragment;
        const unsigned long long group = k_hashes + (unsigned long long)k_group * k_sector;
        const unsigned long long size = fstat(fragment, &info) == 0 ? (unsigned long long)info.st_size : 0;
        const unsigned long long groups = size > k_hashes ? size - k_hashes : 0, rest = groups % group;
        const unsigned long long held = groups / group * k_group + (rest > k_hashes ? (rest - k_hashes) / k_sector : 0);
        if (held > k_fragment || (held < k_fragment && i + 1 < count))
            return fail(d, "The Xbox 360 copy is incomplete: ", strrchr(path, '/') + 1);
        sectors += held;
    }
    d->length = (d->first + sectors) * k_sector;
    return find_partition(d) && identify(d);
}

// Looks through folder, which may be a whole USB drive with other games on it. Leaves the right disc open.
static int open_folder(disc *d, const char *folder, int depth, int *found)
{
    DIR *listing = opendir(folder);
    if (!listing)
        return fail(d, "Cannot open that folder.", 0);
    int ok = 0;
    for (struct dirent *entry; !ok && (entry = readdir(listing)) != 0;) {
        char path[k_path];
        struct stat info;
        const size_t length = strlen(entry->d_name);
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0 ||
            (size_t)snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name) >= sizeof(path) ||
            lstat(path, &info) != 0 || !S_ISDIR(info.st_mode))
            continue;
        if (length > 5 && strcmp(entry->d_name + length - 5, ".data") == 0) {
            *found = 1;
            ok = open_installed(d, path);
            if (!ok)
                close_disc(d);
        } else if (depth < 6) {
            ok = open_folder(d, path, depth + 1, found);
        }
    }
    closedir(listing);
    return ok;
}

int port_ios_import_disc(const char *path, const char *root, port_ios_progress progress, void *context,
                         char *error, unsigned long error_size)
{
    disc d = { .error = error, .error_size = error_size };
    struct stat info;
    port_ios_import_recover(root);
    int ok, found = 0;
    if (stat(path, &info) == 0 && S_ISDIR(info.st_mode)) {
        ok = open_folder(&d, path, 0, &found);
        if (!ok && !found)
            fail(&d, "No Xbox 360 copy found there. Choose the folder that holds the game's file and its .data folder.", 0);
    } else {
        ok = open_image(&d, path);
    }
    ok = ok && install(&d, root, progress, context);
    close_disc(&d);
    return ok;
}

int port_ios_import_complete(const char *root)
{
    static const char *const required[] = { STAGE, "default.xex", "maps/mainmenu.map", "maps/h100.map" };
    for (unsigned i = 0; i < 4; i++) {
        char path[k_path * 2];
        snprintf(path, sizeof(path), "%s/%s", root, required[i]);
        if ((access(path, R_OK) == 0) != (i != 0))
            return 0;
    }
    return 1;
}

// "H3SP", version 2, header size, whole file size: all little-endian.
int port_ios_shader_pack_valid(const char *path)
{
    unsigned char header[16];
    struct stat info;
    const int file = open(path, O_RDONLY);
    if (file < 0)
        return 0;
    const int ok = fstat(file, &info) == 0 && read_at(file, header, sizeof(header), 0);
    close(file);
    return ok && be32(header) == 0x48335350 && le32(header + 4) == 2 && le32(header + 8) >= 16 &&
           le32(header + 12) == (unsigned long long)info.st_size;
}

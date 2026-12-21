// SPDX-License-Identifier: GPL-3.0-only
#include "remote.h"
#include "build/platform.h"
#include <openssl/evp.h>
#include <stdlib.h>
#include <string.h>

static int git(const char *work, char *const command[], FILE *output) {
    char ca[WPK_PATH + 32], home[WPK_PATH + 8], config[WPK_PATH + 32], path[WPK_PATH + 8];
    char environment_file[WPK_PATH];
    const char *cert = getenv("WNDPKG_CA_FILE"), *bin = getenv("PATH");
    if (!wpk_join(environment_file, work, "git-config")) return 0;
    int a = snprintf(ca, sizeof ca, "http.sslCAInfo=%s", cert ? cert : "");
    int b = snprintf(home, sizeof home, "HOME=%s", work);
    int c = snprintf(config, sizeof config, "GIT_CONFIG_GLOBAL=%s", environment_file);
    int d = snprintf(path, sizeof path, "PATH=%s", bin ? bin : "");
    if (a < 0 || a >= (int)sizeof ca || b < 0 || b >= (int)sizeof home || c < 0 || c >= (int)sizeof config ||
        d < 0 || d >= (int)sizeof path || (cert && *cert && !wpk_absolute(cert))) return 0;
    char *args[40] = {
        "git", "-c", "protocol.allow=never", "-c", "protocol.https.allow=always",
        "-c", "http.sslVerify=true", "-c", "http.followRedirects=false",
        "-c", "http.lowSpeedLimit=1024", "-c", "http.lowSpeedTime=30",
        "-c", "fetch.fsckObjects=true", "-c", "maintenance.auto=false", "-c", "gc.auto=0"
    };
    size_t n = 0;
    while (args[n]) ++n;
    if (cert && *cert) { args[n++] = "-c"; args[n++] = ca; }
    for (size_t i = 0; command[i]; ++i) {
        if (n + 1 >= sizeof args / sizeof *args) return 0;
        args[n++] = command[i];
    }
    char *env[] = {"GIT_ALLOW_PROTOCOL=https", config, "GIT_CONFIG_NOSYSTEM=1", "GIT_TERMINAL_PROMPT=0",
                  home, "LC_ALL=C", path,
#ifdef _WIN32
                  NULL, NULL
#else
                  NULL
#endif
    };
#ifdef _WIN32
    char system[WPK_PATH + 16];
    const char *root = getenv("SystemRoot");
    int len = root ? snprintf(system, sizeof system, "SystemRoot=%s", root) : -1;
    if (len < 0 || len >= (int)sizeof system) return 0;
    env[7] = system;
#endif
    return wind_spawn_env(args, output, work, env) == 0;
}

static int blob_matches(const char *path, const unsigned char *oid, size_t length) {
    static const char digits[] = "0123456789abcdef";
    FILE *file = wpk_open_read(path);
    if (!file) return 0;
    long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    char header[64];
    int n = snprintf(header, sizeof header, "blob %ld", size);
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    int ok = size >= 0 && n > 0 && n < (int)sizeof header && !fseek(file, 0, SEEK_SET) && ctx &&
        EVP_DigestInit_ex(ctx, length == 40 ? EVP_sha1() : EVP_sha256(), NULL) &&
        EVP_DigestUpdate(ctx, header, (size_t)n + 1);
    unsigned char buffer[16384], digest[32];
    unsigned digest_length = 0;
    while (ok) {
        size_t used = fread(buffer, 1, sizeof buffer, file);
        ok = EVP_DigestUpdate(ctx, buffer, used);
        if (used < sizeof buffer) break;
    }
    if (ok) ok = !ferror(file) && EVP_DigestFinal_ex(ctx, digest, &digest_length) && (size_t)digest_length * 2 == length;
    EVP_MD_CTX_free(ctx);
    fclose(file);
    for (size_t i = 0; ok && i < digest_length; ++i)
        if (oid[2 * i] != digits[digest[i] >> 4] || oid[2 * i + 1] != digits[digest[i] & 15]) ok = 0;
    return ok;
}

static int tree_matches(const unsigned char *data, size_t length, size_t oid_length, const char *directory) {
    size_t count = 0;
    for (size_t i = 0; i < length;) {
        const unsigned char *line = data + i, *end = memchr(line, 0, length - i);
        if (!end || ++count > WPK_MAX_ENTRIES || (size_t)(end - line) <= 13 + oid_length ||
            (memcmp(line, "100644 ", 7) && memcmp(line, "100755 ", 7))) return 0;
        const unsigned char *oid = line + 12, *name = oid + oid_length + 1;
        if (memcmp(line + 7, "blob ", 5) || name[-1] != '\t' ||
            !wpk_case_order(wpk_leaf((const char *)name), ".gitmodules")) return 0;
        char member[WPK_PATH], path[WPK_PATH];
        if (!wpk_archive_member((const char *)name, 0, member)) return 0;
        if (directory && (!wpk_join(path, directory, member) || !blob_matches(path, oid, oid_length))) return 0;
        i = (size_t)(end - data) + 1;
    }
    return count != 0;
}

static WpkStatus capture(const char *work, const char *file, char *const args[], size_t limit,
                         WpkBytes *bytes, WpkError *error) {
    FILE *out = wpk_open_new(file);
    if (!out) return wpk_error(error, "Cannot create Git output staging file");
    int ok = git(work, args, out);
    if (fclose(out) || !ok) return wpk_error(error, "Git could not inspect the fetched commit");
    return wpk_read_bytes(file, limit, bytes, error);
}

WpkStatus wpk_fetch_git(const char *store, const char *source, char work[WPK_PATH],
                        char tree[WPK_PATH], WpkError *error) {
    char url[WPK_REMOTE_URL], commit[65], repo[WPK_PATH], list[WPK_PATH], revision[WPK_PATH], archive[WPK_PATH];
    if (!wpk_git_source(source, url, commit))
        return wpk_error(error, "Expected an HTTPS Git URL with a full commit ID after '#'");
    if (wpk_stage_directory(store, work, error) != WPK_OK) return WPK_ERROR;
    if (!wpk_join(repo, work, "repository") || !wpk_join(list, work, "tree-list") ||
        !wpk_join(revision, work, "revision") || !wpk_join(archive, work, "tree.tar") ||
        !wpk_join(tree, work, "tree")) return wpk_error(error, "Git staging path is too long");
    char repo_arg[WPK_PATH + 16], archive_arg[WPK_PATH + 16];
    snprintf(repo_arg, sizeof repo_arg, "--git-dir=%s", repo);
    snprintf(archive_arg, sizeof archive_arg, "--output=%s", archive);
    char *init[] = {"init", "--quiet", "--bare", "--template=",
                   strlen(commit) == 64 ? "--object-format=sha256" : "--object-format=sha1", repo, NULL};
    char *fetch[] = {repo_arg, "fetch", "--quiet", "--no-tags", "--no-recurse-submodules",
                     "--depth=1", "--", url, commit, NULL};
    if (!git(work, init, NULL) || !git(work, fetch, NULL)) return wpk_error(error, "Cannot fetch the pinned Git commit");
    char *rev[] = {repo_arg, "rev-parse", "--verify", "FETCH_HEAD^{commit}", NULL};
    WpkBytes bytes;
    if (capture(work, revision, rev, 128, &bytes, error) != WPK_OK) return WPK_ERROR;
    size_t n = strlen(commit);
    int match = bytes.length == n + 1 && bytes.data[n] == '\n' && !memcmp(bytes.data, commit, n);
    free(bytes.data);
    if (!match) return wpk_error(error, "Fetched Git revision does not match the requested commit");
    char *ls[] = {repo_arg, "ls-tree", "-r", "-z", "--full-tree", commit, NULL};
    if (capture(work, list, ls, WPK_INDEX_BYTES, &bytes, error) != WPK_OK) return WPK_ERROR;
    WpkStatus status = WPK_OK;
    if (!tree_matches(bytes.data, bytes.length, n, NULL))
        status = wpk_error(error, "Git snapshot contains a link, submodule or unsupported tree entry");
    if (status == WPK_OK) {
        char *pack[] = {repo_arg, "archive", "--format=tar", archive_arg, commit, NULL};
        if (!git(work, pack, NULL)) status = wpk_error(error, "Cannot stage the pinned Git tree");
        char digest[WPK_SHA256];
        if (status == WPK_OK && (wpk_sha256_file(archive, WPK_DOWNLOAD_BYTES, digest, error) != WPK_OK ||
            wpk_mkdirs(tree, error) != WPK_OK)) status = WPK_ERROR;
        if (status == WPK_OK) status = wpk_unpack(archive, tree, error);
        if (status == WPK_OK && !tree_matches(bytes.data, bytes.length, n, tree))
            status = wpk_error(error, "Git archive does not contain the exact committed files");
    }
    free(bytes.data);
    return status;
}

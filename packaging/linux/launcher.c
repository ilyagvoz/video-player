/* The first program that runs in the Linux AppImage (AppRun). It starts
 * usr/bin/VideoPlayer, with what this computer lacks lent to it:
 *
 * Some libraries should be the computer's own, because they belong to its
 * graphics driver, its desktop or its fonts, or because the distribution
 * keeps them safe: the libraries in usr/lib/if-missing, one folder each. Most
 * desktops have them all. For each one that this computer hasn't got, the copy
 * in the AppImage is used, and only for that one: copies of the rest would
 * stand in the way of the computer's own (an old libwayland-client breaks
 * newer graphics drivers; an old libva can't load a newer driver's decoder).
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void fail(const char *what)
{
    fprintf(stderr, "Video Player: %s: %s\n", what, strerror(errno));
    exit(127);
}

static char *join(const char *a, const char *b, const char *c)
{
    char *s = NULL;
    if (asprintf(&s, "%s%s%s", a, b, c) < 0)
        fail("out of memory");
    return s;
}

int main(int argc, char **argv)
{
    (void)argc;
    char here[PATH_MAX];
    const ssize_t n = readlink("/proc/self/exe", here, sizeof here - 1);
    if (n <= 0)
        fail("cannot tell where the program is");
    here[n] = '\0';
    *strrchr(here, '/') = '\0';

    const char *given = getenv("LD_LIBRARY_PATH");
    char *path = strdup(given ? given : "");
    char *lent = join(here, "/usr/lib/if-missing", "");
    DIR *dir = opendir(lent);
    for (struct dirent *e; dir && (e = readdir(dir));) {
        if (e->d_name[0] == '.')
            continue;
        /* Each folder has the name of the library in it. */
        void *lib = dlopen(e->d_name, RTLD_LAZY | RTLD_LOCAL);
        if (lib)
            continue;   /* left open: soon this program is another one */
        char *folder = join(lent, "/", e->d_name);
        path = *path ? join(path, ":", folder) : folder;
        if (getenv("VP_LAUNCHER_LOG"))
            fprintf(stderr, "Video Player: this computer has no %s: using the AppImage's\n", e->d_name);
    }
    if (*path)
        setenv("LD_LIBRARY_PATH", path, 1);

    /* X11, also inside a Wayland desktop (all but the barest offer it): the
     * player keeps the window's place, and Wayland lets no program do that.
     * Wayland where there is no X11. A choice made outside stands. */
    setenv("QT_QPA_PLATFORM", "xcb;wayland", 0);

    char *program = join(here, "/usr/bin/VideoPlayer", "");
    argv[0] = program;
    execv(program, argv);
    fail(program);
}

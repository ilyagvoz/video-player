// Checks the stand-in silent server (silent_drive.cpp) itself: a look that
// waits must go on once the "server answers again" file (VP_SILENT_RELEASE)
// exists, also when that file lies in the folder whose looks wait
// (VP_SILENT_LOOKS). The stand-in's own look for that file must not wait as
// a look under the folder does: it did once, and looked again, and again,
// until the stack ran out (a crash).
//
//   silent_release_probe WORK_DIR    (run with LD_PRELOAD=the stand-in)
//
// Makes WORK_DIR/share/film, has looks under WORK_DIR/share wait, looks at
// the film, and makes WORK_DIR/share/back a moment later from another
// thread. Exit 0 when the look ended with an answer, 1 when it didn't.

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

int main(int argc, char **argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: silent_release_probe WORK_DIR\n");
        return 2;
    }
    const std::string work = argv[1];
    const std::string share = work + "/share";
    const std::string film = share + "/film";
    const std::string back = share + "/back";
    mkdir(work.c_str(), 0755);
    mkdir(share.c_str(), 0755);
    unlink(back.c_str());
    if (const int fd = open(film.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644); fd >= 0)
        close(fd);
    setenv("VP_SILENT_LOOKS", share.c_str(), 1);
    setenv("VP_SILENT_RELEASE", back.c_str(), 1);
    unsetenv("VP_SILENT_THREAD");

    std::thread answer([back] {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        if (const int fd = open(back.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644); fd >= 0)
            close(fd);
    });
    const auto start = std::chrono::steady_clock::now();
    struct stat st;
    const int r = stat(film.c_str(), &st);   // waits until "back" exists
    const double waited =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    answer.join();
    std::printf("stat answered %d after %.3f s\n", r, waited);
    if (r != 0) {
        std::printf("FAIL: the look found no film\n");
        return 1;
    }
    if (waited < 0.15) {
        std::printf("FAIL: the look didn't wait (is the stand-in loaded?)\n");
        return 1;
    }
    std::printf("PASS\n");
    return 0;
}

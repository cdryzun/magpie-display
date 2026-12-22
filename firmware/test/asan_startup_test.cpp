#include <cstdio>

#if defined(__linux__)
#include <spawn.h>
#include <sys/wait.h>

extern char** environ;
#endif

int main(int argc, char** argv) {
#if defined(__linux__)
  if (argc > 1) return 0;
  constexpr int kLaunches = 100;
  for (int attempt = 0; attempt < kLaunches; ++attempt) {
    pid_t child = 0;
    char childArg[] = "--child";
    char* childArgv[] = {argv[0], childArg, nullptr};
    const int err = posix_spawn(&child, "/proc/self/exe", nullptr, nullptr,
                                childArgv, environ);
    if (err != 0) {
      std::fprintf(stderr, "ASan startup spawn failed: %d\n", err);
      return 1;
    }
    int status = 0;
    if (waitpid(child, &status, 0) != child || !WIFEXITED(status) ||
        WEXITSTATUS(status) != 0) {
      std::fprintf(stderr, "ASan startup failed on launch %d; status=%d\n",
                   attempt + 1, status);
      return 1;
    }
  }
  std::printf("PASS %d ASan process launches\n", kLaunches);
#else
  (void)argc;
  (void)argv;
  std::puts("PASS ASan startup (Linux address-layout regression only)");
#endif
  return 0;
}

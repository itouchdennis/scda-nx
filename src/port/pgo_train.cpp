// SCDA_PGO=train builds only (cmake/portable.cmake): SIGUSR1 writes the counts of the game code so far, and the run goes
// on counting. The game leaves without the exit handlers that would write them.
#include <csignal>

extern "C" void __gcov_dump(void);
extern "C" void __gcov_reset(void);

namespace {

struct Handler {
    Handler() {
        std::signal(SIGUSR1, [](int) {
            __gcov_dump();   // merged into the files of the dumps before
            __gcov_reset();  // counted from zero again, and the next dump allowed
        });
    }
} g_handler;

}  // namespace

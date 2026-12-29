#include "tello_app.h"
#include <string.h>
#ifdef HAVE_NCNN
#include "distance_test.h"
#endif

int main(int argc, char *argv[])
{
#ifdef HAVE_NCNN
    if (argc > 1 && strcmp(argv[1], "--test-distance") == 0)
        return test_distance(argc - 2, argv + 2);
#endif
    TelloApp app;
    return app.run(argc, argv);
}

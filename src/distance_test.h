#ifndef DISTANCE_TEST_H
#define DISTANCE_TEST_H

// Runs "tello --test-distance": measures the speed of the distance estimate on this
// device, and its error on photos or video moments with a known distance.
int test_distance(int argc, char *argv[]);

#endif // DISTANCE_TEST_H

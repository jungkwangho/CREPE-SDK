#pragma once
#include <stdint.h>

/* A C++ class: `// @rpc` binds its public member functions, called on the
 * global object below (motor.setSpeed(3), motor.speed()). */
// @rpc
class Motor {
public:
    void setSpeed(int32_t s) { speed_ = s; }
    int32_t speed() const { return speed_; }
    /* v times the speed: a reference argument, the shell variable changes. */
    void scale(int32_t &v) const { v = v * speed_; }

private:
    int32_t speed_ = 0;
};

extern Motor motor;

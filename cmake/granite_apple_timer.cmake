# Granite (third_party/parallel-gs/Granite) sleeping on macOS. util/timer.cpp's sleep_until_nsecs waits for a time on
# CLOCK_MONOTONIC with clock_nanosleep(TIMER_ABSTIME), which macOS does not have. On __APPLE__ it sleeps instead for
# what is left of the time (nanosleep, on the clock get_current_time_nsecs reads), again when woken early. Written on
# every system, as the other edits are, so that a release's source is the same everywhere; compiled only on Apple.
# Made as cmake/granite_depth_bounds.cmake makes its edits (kf4_granite_edit).
function(kf4_granite_apple_timer granite)
    kf4_granite_edit(${granite}/util/timer.cpp
        "#else\n\tconstexpr auto timebase = CLOCK_MONOTONIC;\n\tstruct timespec ts = {};\n\tts.tv_sec = timepoint / 1000000000ll;"
        "#elif defined(__APPLE__) // (holyland: cmake/granite_apple_timer.cmake) no clock_nanosleep on macOS\n\tint64_t left;\n\twhile ((left = timepoint - get_current_time_nsecs()) > 0)\n\t{\n\t\tstruct timespec ts = { time_t(left / 1000000000ll), long(left % 1000000000ll) };\n\t\tnanosleep(&ts, nullptr);\n\t}"
        TRUE)
endfunction()

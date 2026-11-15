#pragma once

namespace occult {
    class cst;

    // `T* v = v.ctor(args);` -> allocate v first, then run the call on it
    void lower_self_construction(cst* root, bool target_win64);
} // namespace occult

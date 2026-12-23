#pragma once

#include <pl/Mod.hpp>

namespace rerolls {

class Rerolls {
  public:
    static Rerolls &getInstance();

    Rerolls();

    [[nodiscard]] ll::mod::NativeMod &getSelf() const { return mSelf; }

    bool load();
    bool enable();
    bool disable();
    bool unload();

  private:
    ll::mod::NativeMod &mSelf;
};

} // namespace rerolls

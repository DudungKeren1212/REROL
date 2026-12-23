#pragma once

#include "EntityContext.h"

// Minimal Actor: Rerolls only needs it as the "this" type of the tick hooks.
class Actor {
public:
    CLASS_FIELD(EntityContext, mEntityContext, 0x8);
};

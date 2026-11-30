#pragma once
// Transactional replacement of a live texture handle (SDL2 backend; header-only so a host test can
// exercise the real logic with fake create/update/destroy callables).
//
// Contract: the current handle is untouched on every failure. A new handle that was created but could
// not be filled is destroyed exactly once. On success the old handle is destroyed exactly once AFTER it
// has been replaced, and the new one is owned by the caller's variable.
namespace nxui {

template <class Handle, class Create, class Update, class Destroy>
bool swapTexture(Handle& current, Create create, Update update, Destroy destroy) {
    Handle next = create();
    if (!next) return false;                 // nothing was created: current is unchanged
    if (!update(next)) {                     // could not fill it: drop only the new one
        destroy(next);
        return false;
    }
    Handle old = current;
    current = next;
    if (old) destroy(old);
    return true;
}

} // namespace nxui
